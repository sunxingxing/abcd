// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CREATION_TREE_CONTEXT_H_
#define ABCD_SOURCE_CREATION_TREE_CONTEXT_H_

#include "class_tree_context.h"
#include "concurrent_context.h"
#include "abcd/analysis/function_creation_sites.h"

namespace abcd::source {
struct ObjectCreationContexts;
struct ObjectDefinedMember {
  analysis::IrRevision revision;
  analysis::OpId allocation, creation, definition;
  MemberDefinitionKey key;
  abc::ClassMethodKind kind;
};
enum class CreationContextError : std::uint8_t {
  kSite, kProfile, kRole, kKind, kName, kSignature, kResourceLimit, kWorkLimit
};
struct CreationContextFailure {
  std::variant<CreationContextError, abc::MetadataError, abc::FrameError> error;
  std::optional<ConcurrentFailure> concurrent;
};
// kObjectMethod: an indexed object-literal buffer method (shorthand syntax).
enum class CreationContextMode : std::uint8_t { kFunction, kMethodBody, kObjectMethod };
// Actual DEFINEFUNC occurrence, not a class-buffer member or a proof that
// captures/home-object obligations are closed. Factory body verification
// remains mandatory; no arbitrary caller-supplied tree can acquire this owner.
class CreationTreeContext {
 public:
  CreationTreeContext(CreationTreeContext&&) noexcept = default;
  CreationTreeContext& operator=(CreationTreeContext&&) noexcept = default;
  [[nodiscard]] static std::variant<CreationTreeContext, CreationContextFailure> Resolve(
      const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
      const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites& sites,
      analysis::FunctionSiteId site, RouteInputIdentity identity, analysis::SemanticBudget budget = {},
      CreationContextMode mode = CreationContextMode::kFunction);
  // Batch: original creation and the separately proved object installation.
  // A named installation validates its runtime name. A computed installation
  // retains the original key occurrence for the source literal to evaluate.
  [[nodiscard]] static std::variant<ObjectCreationContexts, CreationContextFailure> ResolveObjectMembers(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      const abc::MethodLookup&, const analysis::MethodRoleIndex&,
      const analysis::FunctionCreationSites&, ClassCreator,
      std::span<const MemberDefinitionSite>, RouteInputIdentity,
      analysis::SemanticBudget = {});
  const ObjectDefinedMember* ObjectDefinition() const { return object_ ? &*object_ : nullptr; }
  const RouteInputIdentity& Identity() const { return identity_; }
  const analysis::FunctionCreationSite& Site() const { return site_; }
  abc::MethodPosition Position() const { return site_.resolved.position; }
  const abc::FrameLayout& Frame() const { return frame_; }
  std::u16string_view Name() const { return name_; }
  CallableKind Callable() const { return callable_; }
  const ConcurrentMetadata* Concurrent() const { return concurrent_ ? &*concurrent_ : nullptr; }
  Strictness Mode() const { return Strictness::kStrict; }
  std::size_t AllocatedBytes() const { return sizeof(*this) + (name_.capacity() + 1) * sizeof(char16_t) + (concurrent_ ? concurrent_->allocated_bytes : 0); }
  std::uint64_t Work() const { return work_; }
 private:
  CreationTreeContext() = default;
  RouteInputIdentity identity_;
  analysis::FunctionCreationSite site_{};
  abc::FrameLayout frame_;
  std::u16string name_;
  CallableKind callable_ = CallableKind::kFunction;
  std::uint64_t work_ = 0;
  std::optional<ConcurrentMetadata> concurrent_;
  std::optional<ObjectDefinedMember> object_;
};
struct ObjectCreationMember {
  analysis::OpId creation;
  std::optional<CreationTreeContext> context;
};
struct ObjectCreationContexts {
  analysis::IrRevision revision;
  std::vector<ObjectCreationMember> members;  // Sorted by original working creation.
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
}  // namespace abcd::source
#endif
