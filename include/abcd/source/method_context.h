// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_METHOD_CONTEXT_H_
#define ABCD_SOURCE_METHOD_CONTEXT_H_

#include "abcd/memory_limit.h"

#include "abcd/abc/method_body.h"
#include "abcd/abc/literal_array.h"
#include "abcd/abc/module_info.h"
#include "abcd/abc/string_entity.h"
#include "abcd/source/global_reference.h"
#include "abcd/source/scalar_expression.h"

namespace abcd::abc {
class MethodLookup;
}
namespace abcd::analysis {
class MethodRoleIndex;
struct AwaitSite;
}

// Per-method constant/module/global context shared by value-tree stages,
// with the typed failures of constant and object-buffer reads.
namespace abcd::source {
enum class BodyEmitError {
  kExceptionRegions,
  kUnsupportedInstruction,
  kAccumulatorHole,
  kMissingTerminator,
  kTrailingInstructions,
  kExpression,
  kMissingConstants,
  kConstant,
  kIndexedName,
  kCreation,
  kResourceLimit,
  kWorkLimit,
  kMissingModule,
  kModuleBinding,
  kGlobalScope,
  kGlobalReference,
  kCurrentFunctionBinding,
  kInternalValue
};
enum class ObjectBufferError {
  kShape,
  kKey,
  kValue,
  kDuplicateKey,
  kResourceLimit,
  kWorkLimit
};
struct BodyEmitFailure {
  BodyEmitError kind;
  abc::CodeOffset offset;
  std::optional<analysis::ScalarError> scalar_error;
  std::optional<EmitError> emit_error;
  std::optional<abc::MetadataError> metadata_error = {};
  std::optional<abc::LiteralFailure> literal_error = {};
  std::optional<ObjectBufferError> object_error = {};
};
using BodyEmitResult = std::variant<std::size_t, BodyEmitFailure>;
enum class BodyLayout : std::uint8_t { kOriginal, kNormalizedAsync };
struct MethodConstants {
  MethodConstants(const corpus::AbcFile& input, const abc::Header& profile,
                  const abc::MetadataIndex& metadata, abc::EntityOffset target,
                  const abc::ModuleInfo* owner_module = nullptr,
                  const analysis::MethodRoleIndex* method_roles = nullptr,
                  std::optional<GlobalScope> scope = {},
                  std::span<const std::string_view> parameters = {})
      : file(input), header(profile), index(metadata), method(target),
        module(owner_module), roles(method_roles),
        global_scope(scope), source_parameters(parameters) {}
  const corpus::AbcFile& file;
  const abc::Header& header;
  const abc::MetadataIndex& index;
  abc::EntityOffset method;
  // Caller-proven same-record module. Null keeps standalone function emission
  // from inventing a lexical import binding.
  const abc::ModuleInfo* module = nullptr;
  const analysis::MethodRoleIndex* roles = nullptr;
  std::optional<GlobalScope> global_scope;
  // Caller-proven source-formal names, in ABI parameter order; empty falls
  // back to private $pN bindings without guessing from method-table names.
  std::span<const std::string_view> source_parameters;
  const abc::MethodLookup* leaf_methods = nullptr;
  // Optional owner-verified normalized-body index -> original ABC PC mapping.
  // Borrowed only for synchronous emission; child methods never inherit it.
  std::span<const abc::CodeOffset> source_pcs;
  // Native async owner only: normalized await sites with original region
  // evidence. Borrowed alongside source_pcs, never inherited by child methods.
  std::span<const analysis::AwaitSite> awaits;
  // kNormalizedAsync requires successful ProveAsyncCompletion on this body:
  // rebased user handlers, private state and rejected-await register proof.
  // Never inherit this owner premise when expanding a child method.
  BodyLayout body_layout = BodyLayout::kOriginal;
};

}  // namespace abcd::source
#endif  // ABCD_SOURCE_METHOD_CONTEXT_H_
