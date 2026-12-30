// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <map>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "abcd/artifact/frontend.h"

namespace abcd::artifact {
// Traverse only demanded receiver slots. Each origin gets one shortest
// witness, even through recursive forwarding or a diamond of wrappers.
// All pointers borrow the completed argument collection for this export.
class CallbackForwarding {
  using Slot = std::pair<std::size_t, unsigned>;
  std::vector<const FunctionArgument*> incoming_;
  static Slot Destination(const FunctionArgument* edge) { return {edge->callee, edge->slot}; }

 public:
  explicit CallbackForwarding(std::span<const FunctionArgument> arguments) {
    incoming_.reserve(arguments.size());
    for (const auto& argument : arguments) incoming_.push_back(&argument);
    // All pointers refer into one pinned span. Preserve its order for
    // equal slots so ties between shortest forwarding paths stay stable.
    std::ranges::sort(incoming_, [](const auto* a, const auto* b) {
      const auto left = Destination(a), right = Destination(b);
      return left == right ? a < b : left < right;
    });
  }

  template<class Visit>
  void Trace(std::size_t receiver, unsigned argument, Visit visit, bool include_direct = false) const {
    struct Step {
      Slot slot;
      std::size_t next;
      const FunctionArgument* edge;
    };
    const Slot root{receiver, argument};
    std::set<Slot> seen;
    std::vector<Step> pending;
    std::vector<const FunctionArgument*> chain;
    // Index zero is the implicit root. A leaf needs no worklist allocation.
    for (std::size_t i = 0; i <= pending.size(); ++i) {
      const auto slot = i ? pending[i - 1].slot : root;
      for (const auto* edge : std::ranges::equal_range(incoming_, slot, {}, Destination)) {
        if (const auto* input = std::get_if<ForwardedInput>(&edge->candidate)) {
          const Slot from{edge->caller, input->slot};
          if (from != root && seen.insert(from).second) pending.push_back({from, i, edge});
        } else if (i || include_direct) {
          chain.clear();
          for (auto step = i; step; step = pending[step - 1].next) chain.push_back(pending[step - 1].edge);
          visit(*edge, chain);
        }
      }
    }
  }
};

// A receiver's observations become guard proposals only after projecting
// its direct interface. Forwarded inputs can add addresses at that point,
// but cannot change the interface, even if all their signatures agree.
class CallbackCandidates {
  std::set<std::size_t> functions_;
  std::set<std::uint64_t> tables_;

 public:
  void Include(std::size_t target) { functions_.insert(target); }
  void IncludeTable(VirtualAddress address, std::span<const std::size_t> targets) {
    if (!targets.empty() && tables_.insert(address.value).second)
      functions_.insert(targets.begin(), targets.end());
  }
  // Project each evidence scope before combining the guard addresses.
  void MergeGuardTargets(CallbackCandidates&& other) { functions_.merge(other.functions_); }
  const auto& Functions() const { return functions_; }
};

// A projection of the observed helpers, never a closed dispatch set. Keep
// storage widths separate from low-bit demand and original source types.
class CallbackProjections {
  struct Shape {
    std::uint32_t inputs = 0, wide = 0, reads = 0, writes = 0;
    std::uint32_t extra_outputs = 0;
    unsigned char result = 0, bits = 0;

    static Shape From(const Source& source) {
      Shape shape;
      shape.reads = source.addresses.reads | source.forwarded_addresses.reads;
      shape.writes = source.addresses.writes | source.forwarded_addresses.writes;
      if (source.store_bits) return shape;
      auto signature = source.stateful.result_bits ? source.stateful : source.scalar;
      if (source.extra_outputs) {
        // Only pure register computations describe all secondary publications.
        if (source.load_result || signature.result_bits) return shape;
        signature = source.computation;
        shape.extra_outputs = source.extra_outputs;
      }
      if (source.load_result) {
        const auto& memory = source.memory_parameters;
        if (memory.base >= 32 || (memory.wide_inputs & ~memory.scalar_inputs)) return shape;
        const auto base = 1u << memory.base;
        signature = {memory.scalar_inputs | base, memory.wide_inputs | base,
                     *source.load_result, source.load_bits};
        if (memory.index_width) {
          if (memory.index >= 32 || (memory.index_width != 32 && memory.index_width != 64))
            return shape;
          signature.inputs |= 1u << memory.index;
          if (memory.index_width == 64) signature.wide_inputs |= 1u << memory.index;
        }
        shape.reads |= base;
      }
      if ((signature.result_bits != 32 && signature.result_bits != 64) ||
          signature.result_register >= 32 || (shape.extra_outputs & (1u << signature.result_register)) ||
          (signature.wide_inputs & ~signature.inputs))
        return shape;
      shape.inputs = signature.inputs;
      shape.wide = signature.wide_inputs;
      shape.result = static_cast<unsigned char>(signature.result_register);
      shape.bits = static_cast<unsigned char>(signature.result_bits);
      return shape;
    }
  };
  std::vector<Shape> shapes_;
  std::map<std::size_t, CallbackCandidates> candidates_;

 public:
  CallbackCandidates Take(std::size_t receiver) {
    auto node = candidates_.extract(receiver);
    if (!node) return {};
    return std::move(node.mapped());
  }

  explicit CallbackProjections(std::size_t count) : shapes_(count) {}
  void Observe(std::size_t index, const Source& source) { shapes_.at(index) = Shape::From(source); }
  void Include(std::size_t receiver, std::size_t target) {
    candidates_[receiver].Include(target);
  }
  void IncludeTable(std::size_t receiver, VirtualAddress address, std::span<const std::size_t> targets) {
    if (targets.empty()) return;
    candidates_[receiver].IncludeTable(address, targets);
  }
  struct Summary {
    std::size_t targets = 0, projected = 0;
    bool conflict = false;
    ScalarInterface signature{};
    std::uint32_t extra_outputs = 0;
    std::uint32_t addresses = 0, reads = 0, writes = 0;
    bool Agrees() const { return targets && targets == projected && !conflict; }
  };
  Summary For(const CallbackCandidates& observed) const {
    Summary result;
    if (observed.Functions().empty()) return result;
    result.targets = observed.Functions().size();
    result.addresses = result.reads = result.writes = UINT32_MAX;
    for (const auto id : observed.Functions()) {
      const auto& shape = shapes_.at(id);
      // Address roles can agree even without a result projection. Include
      // every candidate, including unproven targets with empty facts.
      result.addresses &= shape.reads | shape.writes;
      result.reads &= shape.reads;
      result.writes &= shape.writes;
      if (!shape.bits) continue;
      auto& signature = result.signature;
      if (!result.projected) {
        signature = {shape.inputs, shape.wide, shape.result, shape.bits};
        result.extra_outputs = shape.extra_outputs;
      } else {
        result.conflict |= signature.inputs != shape.inputs || signature.wide_inputs != shape.wide ||
                           signature.result_register != shape.result || signature.result_bits != shape.bits ||
                           result.extra_outputs != shape.extra_outputs;
      }
      ++result.projected;
    }
    if (!result.Agrees()) {
      result.signature = {};
      result.extra_outputs = 0;
    }
    return result;
  }
};
}  // namespace abcd::artifact
