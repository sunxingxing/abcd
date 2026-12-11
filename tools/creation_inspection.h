// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TOOLS_CREATION_INSPECTION_H_
#define ABCD_TOOLS_CREATION_INSPECTION_H_

#include <map>
#include <nlohmann/json.hpp>

#include "abcd/analysis/capture_summary.h"
#include "abcd/analysis/creation_binding.h"
#include "abcd/analysis/method_captures.h"

namespace abcd::tools {
using CreationObstacle =
    std::variant<analysis::EnvironmentFlowError, analysis::LexicalError,
                 analysis::EnvironmentError, analysis::CreationError,
                 analysis::CreationBindingError, abc::MethodTargetError,
                 abc::MetadataError, abc::MethodAttributeError,
                 analysis::CaptureSummaryError>;
struct CreationCounts {
  std::uint64_t method_capture_results = 0;
  std::uint64_t method_capture_failures = 0;
  std::size_t method_capture_peak_bytes = 0;
  std::map<analysis::MethodCaptureFailure, std::uint64_t> capture_obstacles;
  std::uint64_t capture_summary_methods = 0;
  std::uint64_t capture_summary_failures = 0;
  std::uint64_t capture_unique_slots = 0;
  std::uint64_t capture_access_sites = 0;
  std::size_t capture_summary_peak_bytes = 0;
  std::uint64_t methods = 0;
  std::uint64_t rejected_methods = 0;
  std::uint64_t sites = 0;
  std::uint64_t bound = 0;
  std::uint64_t failed = 0;
  std::uint64_t unreachable = 0;
  std::uint64_t local_captures = 0;
  std::uint64_t external_captures = 0;
  std::uint64_t sendable_captures = 0;
  std::map<CreationObstacle, std::uint64_t> obstacles;
  std::map<abc::Opcode, std::uint64_t> other_method_instructions;
  CreationCounts& operator+=(const CreationCounts& other);
};
void InspectCreations(const corpus::AbcFile& file, const abc::Header& header,
                      const abc::MetadataIndex& index,
                      const abc::MethodLookup& lookup,
                      const corpus::Sha256& fingerprint,
                      const abc::MethodInfo& method,
                      const abc::MethodBody& body,
                      const analysis::NormalFlow& graph,
                      CreationCounts* counts);
nlohmann::json SerializeCounts(const CreationCounts& counts);
}  // namespace abcd::tools
#endif  // ABCD_TOOLS_CREATION_INSPECTION_H_
