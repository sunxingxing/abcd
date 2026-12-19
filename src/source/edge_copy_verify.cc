// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "edge_copy_index.h"

#include <new>
#include <stdexcept>

namespace abcd::source {
void CopyIndex::Verify(const EdgeCopies& plan) const {
  PhaseArena scratch;
  const auto copies = copies_;
  RequireCopy(plan.temporaries <= copies.size() &&
      (plan.steps.size() <= copies.size() || plan.steps.size() - copies.size() <= plan.temporaries), CopyError::kTemporary);
  std::pmr::vector<analysis::ValueOperand> locations{&scratch};
  std::pmr::vector<std::optional<analysis::ValueOperand>> temporaries{&scratch};
  std::pmr::vector<std::uint8_t> written{&scratch}, read{&scratch};
  locations.reserve(copies.size());
  temporaries.resize(plan.temporaries);
  written.resize(copies.size());
  read.resize(plan.temporaries);
  for (const auto& copy : copies) { locations.emplace_back(copy.destination); }
  for (const auto& step : plan.steps) {
    analysis::ValueOperand token;
    if (const auto* temporary = std::get_if<CopyTempId>(&step.source)) {
      RequireCopy(temporary->value < temporaries.size() && temporaries[temporary->value].has_value(), CopyError::kTemporary);
      token = *temporaries[temporary->value]; read[temporary->value] = 1;
    } else {
      token = std::get<analysis::ValueOperand>(step.source);
      if (const auto* value = std::get_if<analysis::ValueId>(&token))
        if (const auto row = Find(*value)) token = locations[*row];
    }
    if (const auto* temporary = std::get_if<CopyTempId>(&step.destination)) {
      RequireCopy(temporary->value < temporaries.size() && !temporaries[temporary->value], CopyError::kTemporary);
      temporaries[temporary->value] = token;
    } else {
      const auto row = Find(std::get<analysis::ValueId>(step.destination));
      RequireCopy(row && !written[*row], CopyError::kDestination);
      locations[*row] = token; written[*row] = 1;
    }
  }
  for (std::size_t i = 0; i < copies.size(); ++i) {
    RequireCopy(SameCopyValue(locations[i], copies[i].source), CopyError::kValue);
  }
  for (std::size_t i = 0; i < temporaries.size(); ++i) {
    RequireCopy(temporaries[i].has_value() && read[i], CopyError::kTemporary);
  }
}

std::variant<std::uint64_t, CopyError> VerifyEdgeCopies(
    std::span<const ParallelCopy> copies, const EdgeCopies& plan) {
  try {
    PhaseArena scratch;
    CopyIndex(copies, scratch).Verify(plan);
    return std::uint64_t{};
  } catch (CopyError error) { return error;
  } catch (const std::bad_alloc&) { return CopyError::kResourceLimit;
  } catch (const std::length_error&) { return CopyError::kResourceLimit; }
}
}  // namespace abcd::source
