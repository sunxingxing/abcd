// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "parameter_plan.h"

#include <limits>
#include <new>
#include <stdexcept>

namespace abcd::source {
std::variant<ParameterPlan, ParameterPlanError> BuildParameterPlan(
    const analysis::ValueProgram& graph, std::uint32_t parameter_count) {
  using Error = ParameterPlanError;
  constexpr auto kMaxValue = std::numeric_limits<std::uint32_t>::max();
  if (graph.values.size() > kMaxValue)
    return Error::kResourceLimit;
  try {
    ParameterPlan plan;
    plan.revision = graph.revision;
    plan.cfg_revision = graph.cfg_revision;
    plan.formals.resize(parameter_count);
    for (std::size_t i = 0; i < graph.values.size(); ++i) {
      const auto& value = graph.values[i];
      if (value.life != analysis::ValueLife::kLive) continue;
      const auto* entry = std::get_if<analysis::EntryDefinition>(&value.origin);
      const auto* parameter = entry ? std::get_if<analysis::ParameterEntry>(entry) : nullptr;
      if (!parameter) continue;
      if (parameter->index >= parameter_count) return Error::kOrdinal;
      auto& formal = plan.formals[parameter->index];
      if (formal.entry) return Error::kDuplicateEntry;
      formal.entry = analysis::ValueId{static_cast<std::uint32_t>(i)};
    }
    return plan;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
