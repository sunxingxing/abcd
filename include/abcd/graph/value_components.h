// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/graph/dense_components.h"
#include "abcd/ir/value_inputs.h"

namespace abcd::graph {
// Value equations form a graph of definitions, with one arc per use.
// Literal operands and external anchors stay in the owner's input list
// for evaluation but are not vertices in the equation projection.
template <class Participates, class Operand, class Visit>
void VisitValueComponents(const ir::UseChains& inputs,
                          std::pmr::memory_resource& memory,
                          Participates participates, Operand operand,
                          Visit visit) {
  struct Dependencies {
    const ir::UseChains& inputs;
    Participates& participates;
    Operand& operand;
    std::size_t Size() const { return inputs.Size(); }
    bool Includes(std::uint32_t value) const { return participates(value); }
    std::uint32_t First(std::uint32_t value) const {
      return inputs.First(value);
    }
    std::uint32_t Next(std::uint32_t, std::uint32_t use) const {
      return inputs.Next(use);
    }
    std::uint32_t Target(std::uint32_t, std::uint32_t use) const {
      return operand(use).value_or(UINT32_MAX);
    }
  };
  VisitDenseComponents(Dependencies{inputs, participates, operand}, memory,
                       visit);
}
}  // namespace abcd::graph
