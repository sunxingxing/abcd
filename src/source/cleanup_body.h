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
  static CleanupBody Retain(const abc::MethodBody& body, EnvironmentCleanup proof) {
    return CleanupBody{body, std::move(proof), {}, {}, {}};
  }
  CleanupBody(CleanupBody&&) noexcept = default;
  CleanupBody& operator=(CleanupBody&&) noexcept = default;
  static std::variant<CleanupBody, CleanupFailure> Project(abc::MethodBody&,
      abc::ProfileId, const abc::FrameLayout&,
      const CleanupCaptureContext* = nullptr);
  [[nodiscard]] std::variant<std::vector<EnvironmentCleanupSite>, CleanupError> Sites(
      std::optional<abc::CodeOffset> before = {}) const;
  const abc::MethodBody& Original() const { return original_; }
  EnvironmentCleanup TakeProof() && { return std::move(proof_); }
  const EnvironmentCleanup& Proof() const { return proof_; }
  std::optional<CleanupInstructionKind> Kind(analysis::InstructionId id) const {
    return id.value < kinds_.size() ? kinds_[id.value] : std::nullopt;
  }
  std::size_t AllocatedBytes() const { return bytes_; }
 private:
  CleanupBody(abc::MethodBody original, EnvironmentCleanup proof,
      std::vector<std::optional<CleanupInstructionKind>> kinds, std::size_t bytes, std::uint64_t work)
      : original_(std::move(original)), proof_(std::move(proof)),
        kinds_(std::move(kinds)), bytes_(bytes) {}
  abc::MethodBody original_;
  EnvironmentCleanup proof_;
  std::vector<std::optional<CleanupInstructionKind>> kinds_;
  std::size_t bytes_;
};
}  // namespace abcd::source
#endif
