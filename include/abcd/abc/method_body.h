// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ABC_METHOD_BODY_H_
#define ABCD_ABC_METHOD_BODY_H_

#include "abcd/memory_limit.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

#include "abcd/abc/instruction.h"
#include "abcd/abc/metadata_index.h"
#include "abcd/corpus/abc_file.h"

namespace abcd::abc {

struct CodeOffset {
  std::uint32_t value = 0;
  auto operator<=>(const CodeOffset&) const = default;
};

struct CatchTypeIndex {
  std::uint32_t value = 0;
  auto operator<=>(const CatchTypeIndex&) const = default;
};

struct BodyInstruction {
  CodeOffset offset;
  DecodedInstruction decoded;
  std::optional<CodeOffset> branch_target;
};

struct CatchHandler {
  std::optional<CatchTypeIndex> type;
  CodeOffset offset;
  std::uint32_t length = 0;
};

struct TryRegion {
  CodeOffset offset;
  std::uint32_t length = 0;
  std::uint32_t first_handler = 0;
  std::uint32_t handler_count = 0;
};

struct MethodBody {
  std::vector<BodyInstruction> instructions;
  // Preserve file order: sorting overlapping regions or handlers can change
  // catch selection. Handler slices are contiguous in the flat handler array.
  std::vector<TryRegion> tries;
  std::vector<CatchHandler> handlers;
};

enum class BodyError {
  kUnsupportedProfile,
  kFile,
  kMetadataMismatch,
  kCodeRange,
  kEmptyBody,
  kInstruction,
  kRegisterRange,
  kBranchRange,
  kBranchBoundary,
  kMalformedException,
  kExceptionRange,
  kExceptionBoundary,
  kResourceLimit,
};

struct BodyFailure {
  BodyError kind;
  CodeOffset offset;
  std::optional<InstructionError> instruction_error;
  std::optional<corpus::FileError> file_error;
};

struct BodyBudget {
  std::size_t bytes = kProcessMemoryBytes;
  // Optional sizing information from an earlier scan of the unchanged file.
  // Decode still checks every actual instruction and branch boundary.
  std::uint32_t instruction_count_hint = 0;
};

using BodyResult = std::variant<MethodBody, BodyFailure>;

// Bounded synchronous primitive for a future lazy task executor. The caller
// retains the file throughout this call; successful results own all their data.
// This validates encodings/control-flow ranges, not instruction semantics.
[[nodiscard]] BodyResult DecodeMethodBody(const corpus::AbcFile& file,
                                          ProfileId profile,
                                          const CodeInfo& code,
                                          BodyBudget budget = {});

// Inspect a checked body without copying it. A later owning decode may clone
// the same validated bytes before applying context-dependent rewrites.
using BorrowedBodyResult = std::variant<std::shared_ptr<const MethodBody>, BodyFailure>;
[[nodiscard]] BorrowedBodyResult BorrowMethodBody(const corpus::AbcFile&, ProfileId,
                                                  const CodeInfo&, BodyBudget = {});

// Synchronous instruction census with the same structural validation as body
// decoding. Occurrences are provisional until the entire method is checked.
// The visitor receives the live decoder scratch size and can reduce the shared
// byte limit as it retains data. Returning false abandons the census.
namespace detail {
[[nodiscard]] std::optional<BodyFailure> VisitMethodInstructions(
    const corpus::AbcFile&, ProfileId, const CodeInfo&, BodyBudget, void*,
    bool (*)(void*, const BodyInstruction&, std::size_t, std::size_t&));
}
template <class Visitor>
[[nodiscard]] std::optional<BodyFailure> VisitMethodInstructions(
    const corpus::AbcFile& file, ProfileId profile, const CodeInfo& code,
    BodyBudget budget, Visitor visitor) {
  return detail::VisitMethodInstructions(
      file, profile, code, budget, &visitor,
      [](void* context, const BodyInstruction& instruction, std::size_t scratch,
         std::size_t& bytes) {
        return (*static_cast<Visitor*>(context))(instruction, scratch, bytes);
      });
}

}  // namespace abcd::abc
#endif  // ABCD_ABC_METHOD_BODY_H_
