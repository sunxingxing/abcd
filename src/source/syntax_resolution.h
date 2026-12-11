// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SYNTAX_RESOLUTION_H_
#define ABCD_SOURCE_SYNTAX_RESOLUTION_H_

#include "function_context.h"
#include "function_syntax.h"
#include "rest_ownership.h"
#include "tree_constants.h"

namespace abcd::source {
class FilePhasedFunction;
struct ResolvedSyntax {
  FunctionSyntax syntax;
  analysis::IrRevision value_revision;
  analysis::CfgRevision cfg_revision;
  // Name/text payloads reside in syntax; operation IDs still index that prefix.
  std::vector<ExpressionConstant> operations;
  std::optional<TextId> number_type_text;
  std::vector<ConstantProperty> properties;
  // Caller-owned plan outlives View construction and independent checking.
  const ObjectDescriptorPlan* object_descriptors = nullptr;
  std::vector<NameId> object_keys;
  std::shared_ptr<const SendableFunctionStorage> sendable_function_storage;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  // Take this view before moving syntax to the tree builder; retain operation
  // and property arenas until that synchronous construction/checking finishes.
  [[nodiscard]] ExpressionConstants View() const {
    ExpressionConstants result{operations, syntax.names.size(), syntax.texts.size(),
        number_type_text, properties};
    result.object_descriptors = object_descriptors; result.object_keys = object_keys;
    result.sendable_function_storage = sendable_function_storage;
    return result;
  }
};
enum class SyntaxResolutionError : std::uint8_t {
  kContext, kParameters, kResourceLimit, kWorkLimit
};
struct SyntaxRestFailure {
  SyntaxResolutionError kind = SyntaxResolutionError::kParameters;
  RestOwnershipError cause = RestOwnershipError::kOrder;
  std::optional<analysis::OpId> operation;
  std::optional<abc::CodeOffset> pc;
};
using SyntaxResolutionFailure =
    std::variant<SyntaxResolutionError, TreeConstantError, abc::MetadataError,
                 ConcurrentFailure, SyntaxRestFailure>;
// Shared by standalone and family preparation. Context, body and verified
// graph belong to the same unchanged file/method; the context supplies actual
// callable/strictness/frame facts. Owner identifies this syntax occurrence,
// not a method-table index. Defaults, incoming captures/modules and enclosing
// globals are separate proof steps, never inferred from successful naming.
// Existing inputs are caller-admitted. Constants and recovered-name storage,
// including replaced arena capacity, share this additional byte allowance.
[[nodiscard]] std::variant<ResolvedSyntax, SyntaxResolutionFailure>
ResolveFunctionSyntax(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const FunctionContext& context,
    const abc::MethodBody& body, const analysis::ValueProgram& graph,
    FunctionOwnerId owner, analysis::SemanticBudget budget = {},
    std::span<const SignatureConstant> signature = {},
    const CellPlan* cells = nullptr,
    const analysis::ValueEnvironments* environments = nullptr,
    const ObjectDescriptorPlan* object_descriptors = nullptr);
[[nodiscard]] std::variant<ResolvedSyntax, SyntaxResolutionFailure>
ResolveFunctionSyntax(const corpus::AbcFile&, const abc::Header&,
    const abc::MetadataIndex&, const FunctionContext&,
    const abc::MethodBody&, const analysis::ValueProgram&, FunctionOwnerId,
    analysis::SemanticBudget, std::span<const SignatureConstant>, const CellPlan*,
    const analysis::ValueEnvironments*, const ObjectDescriptorPlan*, const FilePhasedFunction*);
}  // namespace abcd::source
#endif
