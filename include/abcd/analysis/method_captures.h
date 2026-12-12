// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_METHOD_CAPTURES_H_
#define ABCD_ANALYSIS_METHOD_CAPTURES_H_

#include "abcd/memory_limit.h"
#include "abcd/analysis/capture_summary.h"

namespace abcd::analysis {
struct CaptureOrigin {
  corpus::Sha256 file;
  abc::ProfileId profile;
  abc::MethodPosition method;
};
enum class MethodCaptureError {
  kContextMismatch,
  kMethodRange,
  kCreationMissing,
  kTargetMismatch,
  kCaptureMissing,
  kResourceLimit
};
using MethodCaptureFailure =
    std::variant<MethodCaptureError, CaptureSummaryError, CreationError,
                 CreationBindingError, abc::MethodTargetError,
                 abc::MetadataError, abc::MethodAttributeError>;
using MethodCaptureResolution =
    std::variant<LexicalBinding, MethodCaptureError, EnvironmentError,
                 CaptureRebaseError>;

// Owned, immutable modern-creation capture facts for one method. Build consumes only flow.environments
// on success; the remaining flow must not be reused for analysis after transfer. It never loads a
// target body. Caller must supply the genuine once-per-file fingerprint and unchanged matching inputs.
// Body/graph/other flow vectors and object overhead are caller admission. This synchronous stage is not
// an asynchronous cache service.
class MethodCaptures {
 public:
  MethodCaptures(MethodCaptures&&) noexcept = default;
  MethodCaptures& operator=(MethodCaptures&&) noexcept = default;
  [[nodiscard]] static std::variant<MethodCaptures, MethodCaptureFailure> Build(
      const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
      CaptureOrigin origin, const abc::MethodBody& body, EnvironmentFlow&& flow);
  // Resolve a direct captured use recorded by target.Captures(). A requirement
  // used only by a nested closure needs later demand propagation; absence here
  // is not proof of invalid bytecode. No graph traversal or target decoding.
  [[nodiscard]] MethodCaptureResolution Resolve(abc::CodeOffset creation,
                                                const MethodCaptures& target,
                                                CapturedSlot captured) const;
  // Transfer a target-entry-relative demand without claiming direct use.
  // Caller supplies demand provenance/reachability and retains creation
  // context. Success proves ancestry/known slot bounds only, not use or
  // initialization. A captured result remains an outward demand; a local result
  // is a caller allocation site, NOT a shared runtime cell. No graph walk or
  // target load.
  [[nodiscard]] MethodCaptureResolution Rebase(abc::CodeOffset creation,
                                               const CaptureOrigin& target,
                                               CapturedSlot demand) const;
  [[nodiscard]] const CaptureOrigin& Origin() const { return origin_; }
  [[nodiscard]] const CaptureSummary& Captures() const { return captures_; }
  [[nodiscard]] std::span<const CreationBinding> Creations() const {
    return {creations_.get(), creations_ ? size_ : 0};
  }
  [[nodiscard]] std::size_t AllocatedBytes() const;

 private:
  [[nodiscard]] std::variant<const CreationBinding*, MethodCaptureError>
  FindCreation(abc::CodeOffset creation, const CaptureOrigin& target) const;
  MethodCaptures(CaptureOrigin origin, EnvironmentIndex&& environments,
                 CaptureSummary&& captures,
                 std::unique_ptr<CreationBinding[]>&& creations,
                 std::size_t size);
  CaptureOrigin origin_;
  EnvironmentIndex environments_;
  CaptureSummary captures_;
  std::unique_ptr<CreationBinding[]> creations_;
  std::size_t size_ = 0;
};
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_METHOD_CAPTURES_H_
