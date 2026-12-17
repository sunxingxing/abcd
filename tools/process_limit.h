// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TOOLS_PROCESS_LIMIT_H_
#define ABCD_TOOLS_PROCESS_LIMIT_H_

#include "abcd/process_memory.h"
#include <cstdint>
#include <optional>
#include <ostream>

#include <nlohmann/json.hpp>

namespace abcd::tools {

enum class LimitKind : std::uint8_t { kAddressSpace, kNone };
struct ProcessLimit {
  LimitKind kind = LimitKind::kNone;
  std::optional<std::uint64_t> bytes;
  bool established = false;
};

[[nodiscard]] ProcessLimit EstablishProcessLimit();
// Peak resident set of this process in bytes, with the platform unit applied
// (Linux reports KiB, Darwin bytes). Absent if the host cannot report it.
using abcd::PeakResidentBytes;
[[nodiscard]] bool ProcessLimitAcceptable(const ProcessLimit& limit);
void ReportProcessMemory(nlohmann::json& report, const ProcessLimit& limit);
// Real allocation failures are observed out of band: a std::new_handler sets a flag before throwing
// std::bad_alloc, so a failure stays visible even when a lower stage folds the exception into its own
// resource-limit error.
void InstallAllocationFailureMonitor();
[[nodiscard]] bool AllocationFailureObserved();
// Consume only this worker's signal. The process diagnostic remains sticky.
bool TakeThreadAllocationFailure();
// Structured diagnostic for a limit that could not be established; written as
// one JSON line {"error":"process_limit","process_limit":{...}}.
void ReportLimitFailure(std::ostream& output, const ProcessLimit& limit);
}  // namespace abcd::tools

#endif  // ABCD_TOOLS_PROCESS_LIMIT_H_
