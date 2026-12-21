// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_EXECUTION_INDEX_H_
#define ABCD_SOURCE_EXECUTION_INDEX_H_

#include "../analysis/method_analysis_context.h"
#include <memory_resource>

namespace abcd::source::detail {

// Original entry-zero execution order only. This query does not prove
// value availability. Consumers needing that proof use VerifyMethodOrder.
// Retain a shared tree rather than borrowing storage a later query may move.
class ExecutionDominance {
 public:
  [[nodiscard]] std::optional<analysis::DominatorError> Index(
      const analysis::ValueProgram& graph) {
    using namespace analysis;
    shared_ = graph.phases.empty() ? MethodAnalysisContext::ShareNormalDominators(graph)
                                   : PhasedAvailabilityScope::ShareDominators(graph);
    if (shared_) return {};
    auto result = BuildValueDominators(graph, {});
    if (const auto* error = std::get_if<DominatorError>(&result)) return *error;
    owned_ = std::get<DominatorTree>(std::move(result));
    return {};
  }
  const analysis::DominatorTree& Tree() const & { return shared_ ? *shared_ : owned_; }

 private:
  std::shared_ptr<const analysis::DominatorTree> shared_;
  analysis::DominatorTree owned_;
};

// Operation -> successful Commit, distinct from Before and exception
// sites. Borrowed only during a synchronous proof. A non-phased method
// has no such sites and needs no operation-sized table.
class ExecutionCommits {
 public:
  explicit ExecutionCommits(std::pmr::memory_resource* memory = std::pmr::new_delete_resource())
      : local_(memory) {}

  enum class MissingOperation { kIgnore, kReject };
  [[nodiscard]] bool Index(const analysis::ValueProgram& graph, MissingOperation missing) {
    using namespace analysis;
    local_.clear();
    shared_ = MethodAnalysisContext::Commits(graph);
    if (shared_ || graph.phases.empty()) return true;
    if (graph.phases.size() != graph.blocks.size() || graph.phases.size() > UINT32_MAX)
      return false;
    local_.resize(graph.ops.size());
    for (std::uint32_t i = 0; i < graph.phases.size(); ++i) {
      const auto& phase = graph.phases[i];
      if (phase.phase != ExceptionPhase::kCommit) continue;
      if (!phase.operation) {
        if (missing == MissingOperation::kReject) return false;
        continue;
      }
      const auto op = phase.operation->value;
      if (op >= local_.size() || local_[op]) return false;
      local_[op] = WorkBlockId{i};
    }
    return true;
  }
  [[nodiscard]] std::optional<analysis::WorkBlockId> operator[](std::size_t operation) const {
    if (shared_) return (*shared_)[operation];
    return local_.empty() ? std::nullopt : local_[operation];
  }

 private:
  const analysis::MethodAnalysisContext::CommitIndex* shared_ = nullptr;
  std::pmr::vector<std::optional<analysis::WorkBlockId>> local_;
};

}  // namespace abcd::source::detail
#endif
