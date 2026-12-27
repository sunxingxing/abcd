// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <map>
#include <set>
#include <span>
#include <vector>

#include "abcd/artifact/frontend.h"

namespace abcd::artifact {
// A projection of the observed helpers, never a closed dispatch set. Keep
// storage widths separate from low-bit demand and original source types.
class CallbackProjections {
  struct Shape {
    std::uint32_t inputs = 0, wide = 0, reads = 0, writes = 0;
    unsigned char result = 0, bits = 0;

    static Shape From(const Source& source) {
      Shape shape;
      shape.reads = source.addresses.reads | source.forwarded_addresses.reads;
      shape.writes = source.addresses.writes | source.forwarded_addresses.writes;
      if (source.extra_outputs || source.store_bits) return shape;
      auto signature = source.stateful.result_bits ? source.stateful : source.scalar;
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
          signature.result_register >= 32 || (signature.wide_inputs & ~signature.inputs))
        return shape;
      shape.inputs = signature.inputs;
      shape.wide = signature.wide_inputs;
      shape.result = static_cast<unsigned char>(signature.result_register);
      shape.bits = static_cast<unsigned char>(signature.result_bits);
      return shape;
    }
  };
  struct Candidates {
    std::set<std::size_t> functions;
    std::set<std::uint64_t> tables;
  };
  std::vector<Shape> shapes_;
  std::map<std::size_t, Candidates> candidates_;

 public:
  std::vector<std::size_t> Targets(std::size_t receiver) const {
    const auto it = candidates_.find(receiver);
    if (it == candidates_.end()) return {};
    return {it->second.functions.begin(), it->second.functions.end()};
  }

  explicit CallbackProjections(std::size_t count) : shapes_(count) {}
  void Observe(std::size_t index, const Source& source) { shapes_.at(index) = Shape::From(source); }
  void Include(std::size_t receiver, std::size_t target) {
    candidates_[receiver].functions.insert(target);
  }
  void IncludeTable(std::size_t receiver, VirtualAddress address, std::span<const std::size_t> targets) {
    if (targets.empty()) return;
    auto& group = candidates_[receiver];
    if (group.tables.insert(address.value).second)
      group.functions.insert(targets.begin(), targets.end());
  }
  struct Summary {
    std::size_t targets = 0, projected = 0;
    bool conflict = false;
    ScalarInterface signature{};
    std::uint32_t addresses = 0, reads = 0, writes = 0;
    bool Agrees() const { return targets && targets == projected && !conflict; }
  };
  Summary For(std::size_t receiver) const {
    Summary result;
    const auto it = candidates_.find(receiver);
    if (it == candidates_.end()) return result;
    result.targets = it->second.functions.size();
    result.addresses = result.reads = result.writes = UINT32_MAX;
    for (const auto id : it->second.functions) {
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
      } else {
        result.conflict |= signature.inputs != shape.inputs || signature.wide_inputs != shape.wide ||
                           signature.result_register != shape.result || signature.result_bits != shape.bits;
      }
      ++result.projected;
    }
    if (!result.Agrees()) result.signature = {};
    return result;
  }
};
}  // namespace abcd::artifact
