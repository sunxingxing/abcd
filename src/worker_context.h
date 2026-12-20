// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SRC_WORKER_CONTEXT_H_
#define ABCD_SRC_WORKER_CONTEXT_H_

#include <cstddef>

namespace abcd {
class PhaseArena;
namespace analysis::detail { class ValueColumns; }
namespace source {
struct FlowKindStorage;
class MethodPerformanceSession;
}

// One context on the executing thread, including serial fallback. No job
// takes this address across a queue. Scopes and diagnostic sessions nest.
class WorkerContext {
 public:
  static WorkerContext& Current() noexcept;
  WorkerContext(const WorkerContext&) = delete;
  WorkerContext& operator=(const WorkerContext&) = delete;

  source::MethodPerformanceSession* metrics = nullptr;
  source::FlowKindStorage& RecoveryRows();
  analysis::detail::ValueColumns& ValueRows() noexcept;

 private:
  friend class PhaseArena;
  WorkerContext() = default;
  source::FlowKindStorage* recovery_ = nullptr;
  PhaseArena* active = nullptr;
  std::size_t used = 0;
  // PhaseArena spills to the paired global allocator when necessary.
  alignas(std::max_align_t) std::byte data[256 * 1024]{};
};

inline WorkerContext& WorkerContext::Current() noexcept {
  static thread_local constinit WorkerContext worker{};
  return worker;
}
}  // namespace abcd
#endif
