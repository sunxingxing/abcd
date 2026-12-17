// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "process_limit.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <new>

namespace {
void Check(bool value) {
  if (!value) std::abort();
}
}  // namespace

int main() {
  using namespace abcd::tools;
#if defined(ABCD_NO_RESOURCE_DIAGNOSTICS)
  Check(!abcd::PeakResidentBytes());
  const auto handler = std::get_new_handler();
  InstallAllocationFailureMonitor();
  Check(std::get_new_handler() == handler);
  nlohmann::json report = nlohmann::json::object();
  ReportProcessMemory(report, EstablishProcessLimit());
  Check(report.empty());
#else
  InstallAllocationFailureMonitor();
  Check(!AllocationFailureObserved());
  // An ordinary allocation never sets the signal.
  delete new int(1);
  Check(!AllocationFailureObserved());
  // A real allocation failure is observed even if the caller swallows it.
  bool thrown = false;
  try {
    void* impossible = ::operator new(std::numeric_limits<std::size_t>::max() / 2);
    ::operator delete(impossible);
  } catch (const std::bad_alloc&) {
    thrown = true;
  }
  Check(thrown && AllocationFailureObserved());
  Check(TakeThreadAllocationFailure());
  Check(!TakeThreadAllocationFailure());
  // Sticky: a failure the caller swallowed or recovered from stays visible.
  delete new int(2);
  Check(AllocationFailureObserved());
  // The report always states whether a limit was established.
  nlohmann::json report;
  ReportProcessMemory(report, EstablishProcessLimit());
  Check(report.contains("peak_rss_bytes"));
  Check(!report.contains("memory_baseline_bytes") && !report.contains("memory_baseline_exceeded"));
  Check(report.at("allocation_failure_observed") == true);
  Check(report.contains("process_limit") && report["process_limit"].contains("established"));
#endif
  std::cout << "process_limit_test: ok\n";
  return EXIT_SUCCESS;
}
