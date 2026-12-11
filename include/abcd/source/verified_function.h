// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_VERIFIED_FUNCTION_H_
#define ABCD_SOURCE_VERIFIED_FUNCTION_H_

#include <memory>
#include <optional>
#include <string_view>
#include <variant>

#include "abcd/analysis/class_method_sites.h"
#include "abcd/analysis/function_creation_sites.h"
#include "abcd/analysis/method_roles.h"
#include "abcd/source/source_tree.h"
#include "abcd/source/function_abi.h"

namespace abcd::source {
struct GlobalScope;
struct TreeFlow;
class ClassTreeContext;
class PrivateClassSignature;
struct FileFunction;
struct PrefixCaptureBinding;
enum class FunctionPrepareError : std::uint8_t {
  kContext, kBody, kValues, kControl, kEvaluation, kConstants, kParameters,
  kTree, kFileChanged, kResourceLimit, kWorkLimit, kAbi
};
struct FunctionPrepareFailure {
  FunctionPrepareError kind;
  std::optional<MethodRouteReceipt> values;
  std::optional<abc::CodeOffset> pc;
  std::optional<EvaluationFailure> evaluation;
};
// Owned immutable syntax plus same-input creation/ABI/source evidence. No public
// constructor accepts a raw tree or a mutable verification report. The factory
// reads the selected ABC body itself and runs the mandatory fresh value route.
// Its printer needs no file/index/SSA readers and cannot invoke legacy writers.
// File identity, metadata, lookup, roles and sites must belong to the same
// immutable input. Their caller-owned storage is outside the method allowance.
// Successful preparation is not source emission or record completion.
// The optional scope is the caller-proven complete generated enclosure, using
// GlobalScope's existing trust contract. Absent scope refuses free global names.
// Printing revalidates the destination scope; preparation cannot authorize a
// later embedding under new shadowing declarations.
class VerifiedFunction {
 public:
  VerifiedFunction(VerifiedFunction&&) noexcept;
  VerifiedFunction& operator=(VerifiedFunction&&) noexcept;
  ~VerifiedFunction();
  [[nodiscard]] static std::variant<VerifiedFunction, FunctionPrepareFailure> PrepareClass(
      const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
      const analysis::MethodRoleIndex& roles, const analysis::ClassMethodSites& sites,
      analysis::ClassSiteId site, RouteInputIdentity identity,
      analysis::SemanticBudget budget = {}, const GlobalScope* scope = nullptr);
  // The enclosing record supplies the resolved creation and observed field
  // lifetimes. This verifies a method body for an Ark class fragment only.
  [[nodiscard]] static std::variant<VerifiedFunction, FunctionPrepareFailure> PreparePrivateClassMember(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&, ClassTreeContext&&,
      std::span<const analysis::PrivateFieldSite>, analysis::SemanticBudget,
      std::span<const PrefixCaptureBinding> prefix_captures = {});
  [[nodiscard]] static std::variant<VerifiedFunction, FunctionPrepareFailure> PreparePrivateClassConstructor(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&, const PrivateClassSignature&,
      RouteInputIdentity, abc::EntityOffset creator, std::span<const analysis::PrivateFieldSite>,
      analysis::SemanticBudget);
  // Verifies an isolated input to the original key conversion, for a
  // commented fragment only. The member ordinal belongs to the cleanup proof.
  [[nodiscard]] static std::variant<VerifiedFunction, FunctionPrepareFailure> PreparePrivateKeyInput(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&, abc::MethodPosition,
      RouteInputIdentity, const FileFunction&, std::size_t member_ordinal, const GlobalScope*,
      analysis::SemanticBudget);
  // Created owners currently require no incoming captures or live ABI-only
  // operands; arrow dynamic-this observations refuse. Expression printing and
  // parent/child capture certification are separate, still-gated obligations.
  [[nodiscard]] static std::variant<VerifiedFunction, FunctionPrepareFailure> PrepareCreated(
      const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
      const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites& sites,
      analysis::FunctionSiteId site, RouteInputIdentity identity,
      analysis::SemanticBudget budget = {}, const GlobalScope* scope = nullptr);
  [[nodiscard]] const FunctionTree& Tree() const;
  [[nodiscard]] const TreeFlow& Flow() const;
  [[nodiscard]] std::u16string_view Name() const;
  [[nodiscard]] const analysis::ClassMethodSite* ClassCreation() const;
  [[nodiscard]] const ClassTreeContext* ClassContext() const;
  [[nodiscard]] const analysis::FunctionCreationSite* FunctionCreation() const;
  [[nodiscard]] const MethodRouteReceipt& Receipt() const;
  [[nodiscard]] const abc::FrameLayout& Frame() const;
  [[nodiscard]] const FunctionAbi& Abi() const;
  [[nodiscard]] std::size_t AllocatedBytes() const;
 private:
  struct Storage;
  [[nodiscard]] static std::variant<VerifiedFunction, FunctionPrepareFailure> Prepare(
      const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, std::unique_ptr<Storage> storage,
      analysis::SemanticBudget budget, const GlobalScope* scope,
      std::span<const analysis::PrivateFieldSite> private_fields = {},
      const PrivateClassSignature* private_constructor = nullptr,
      std::optional<abc::MethodBody> projected_body = {},
      std::span<const PrefixCaptureBinding> prefix_captures = {});
  explicit VerifiedFunction(std::unique_ptr<const Storage> storage);
  std::unique_ptr<const Storage> storage_;
};
}  // namespace abcd::source
#endif
