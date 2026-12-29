// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SRC_WORKER_CONTEXT_H_
#define ABCD_SRC_WORKER_CONTEXT_H_


namespace abcd {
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
  WorkerContext() = default;
  source::FlowKindStorage* recovery_ = nullptr;
};

inline WorkerContext& WorkerContext::Current() noexcept {
  static thread_local constinit WorkerContext worker{};
  return worker;
}
}  // namespace abcd
#endif
