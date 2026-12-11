// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLEANUP_BODY_H_
#define ABCD_SOURCE_CLEANUP_BODY_H_

#include "environment_cleanup.h"
#include "abcd/source/cleanup_origin.h"

namespace abcd::source {
// Owns the original body and cleanup proof. Project keeps the caller's
// existing instructions and detaches its exception tables only after proof.
// Cleanup-only sites remain explicit source provenance.
class CleanupBody {
 public:
  CleanupBody(CleanupBody&&) noexcept = default;
  CleanupBody& operator=(CleanupBody&&) noexcept = default;
  static std::variant<CleanupBody, CleanupFailure> Project(abc::MethodBody&,
      abc::ProfileId, const abc::FrameLayout&, analysis::SemanticBudget = {},
      const CleanupCaptureContext* = nullptr);
  [[nodiscard]] std::variant<std::vector<EnvironmentCleanupSite>, CleanupError> Sites(
      std::size_t remaining_bytes, std::optional<abc::CodeOffset> before = {}) const;
  const abc::MethodBody& Original() const { return original_; }
  const EnvironmentCleanup& Proof() const { return proof_; }
  std::optional<CleanupInstructionKind> Kind(analysis::InstructionId id) const {
    return id.value < kinds_.size() ? kinds_[id.value] : std::nullopt;
  }
  std::size_t AllocatedBytes() const { return bytes_; }
  std::uint64_t Work() const { return work_; }
 private:
  CleanupBody(abc::MethodBody original, EnvironmentCleanup proof,
      std::vector<std::optional<CleanupInstructionKind>> kinds, std::size_t bytes, std::uint64_t work)
      : original_(std::move(original)), proof_(std::move(proof)),
        kinds_(std::move(kinds)), bytes_(bytes), work_(work) {}
  abc::MethodBody original_;
  EnvironmentCleanup proof_;
  std::vector<std::optional<CleanupInstructionKind>> kinds_;
  std::size_t bytes_;
  std::uint64_t work_;
};
}  // namespace abcd::source
#endif
