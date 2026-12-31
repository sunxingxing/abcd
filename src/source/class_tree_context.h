// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_TREE_CONTEXT_H_
#define ABCD_SOURCE_CLASS_TREE_CONTEXT_H_

#include <memory>
#include <utility>

#include "abcd/abc/call_type.h"
#include "abcd/analysis/private_property.h"
#include "abcd/analysis/class_method_sites.h"
#include "abcd/analysis/function_creation_sites.h"
#include "abcd/analysis/method_roles.h"
#include "abcd/source/source_tree.h"
#include "class_creator.h"
#include "concurrent_context.h"

namespace abcd::source {
struct FileFunction;
struct PrivateMemberCreation;
class PrivateClassSignature;
struct PrivateMethodSignature;
struct PrivateNamePreparation;
struct PrivateTemplateSite {
  abc::EntityOffset creator;
  abc::EntityOffset target;
  abc::CodeOffset class_site;
  abc::CodeOffset installation;
  analysis::CreatePrivateNames creation;
  std::uint16_t ordinal;
  analysis::LexicalSlot slot;
  abc::ClassMethodKind kind;
  abc::ClassPlacement placement;
  std::uint16_t length;
};
class ClassCreator;
class CreationTreeContext;
enum class ClassContextError : std::uint8_t {
  kSite, kProfile, kRole, kKind, kName, kSignature, kResourceLimit, kWorkLimit,
  kComputedKey
};
struct ClassConstructorSite {
  abc::EntityOffset target;
  abc::EntityOffset creator;
  abc::CodeOffset pc;
  analysis::ClassCreation creation;
  std::optional<abc::CodeOffset> original_pc;
};
struct PrivateMemberInstallation {
  abc::CodeOffset class_site;
  std::optional<abc::CodeOffset> computed_key;
};
struct LiveClassMember {
  analysis::OpId operation;
  abc::CodeOffset class_site;
  std::optional<analysis::CapturedDepth> private_depth;
};
struct ClassDefinedMember {
  analysis::FunctionCreationSite function;
  // An operation in the creator's live value graph, or an installation
  // retained by the cleanup proof after that graph has been released.
  std::variant<LiveClassMember, PrivateMemberInstallation> definition;
  abc::ClassPlacement placement;
  abc::ClassMethodKind kind;
  // The runtime name is assigned by installation. The method body has no
  // lexical binding for this key and the encoded name cannot print it.
  std::optional<analysis::UseId> computed_key;
  bool AtOperation(analysis::OpId op) const {
    const auto* live = std::get_if<LiveClassMember>(&definition);
    return live && live->operation == op;
  }
};
struct ClassContextFailure {
  std::variant<ClassContextError, abc::MetadataError,
               abc::MethodAttributeError, abc::FrameError, ConcurrentFailure> error;
};
inline std::optional<unsigned> ClassAccessorArity(abc::ClassMethodKind kind) {
  if (kind == abc::ClassMethodKind::kGetter) return 0;
  if (kind == abc::ClassMethodKind::kSetter) return 1;
  return std::nullopt;
}
[[nodiscard]] std::optional<ClassContextError> ValidateClassAccessorSignature(
    const CreationTreeContext&, abc::ClassMethodKind);
[[nodiscard]] bool IsDefinedClassMemberName(std::u16string_view, const CreationTreeContext&, abc::ClassPlacement);
[[nodiscard]] std::variant<std::u16string, ClassContextFailure> ReadClassMemberKey(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&, abc::EntityOffset,
    abc::PoolIndex);
// A selected, actual creation occurrence. It does not claim that every use of
// the same method has this owner, or that the containing class/record is ready.
// Same-file identity/index/roles/sites are caller-owned immutable input facts.
class ClassTreeContext {
 public:
  ClassTreeContext(ClassTreeContext&&) noexcept = default;
  ClassTreeContext& operator=(ClassTreeContext&&) noexcept = default;
  [[nodiscard]] static std::variant<ClassTreeContext, ClassContextFailure> Resolve(
      const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
      const analysis::MethodRoleIndex& roles, const analysis::ClassMethodSites& sites,
      analysis::ClassSiteId site, RouteInputIdentity identity,
      FamilySourceDestination destination = FamilySourceDestination::kUnspecified);
  // Fresh unchanged ReadFunctionValues caller and same file indexes. The class
  // operation must retain its original occurrence and typed heritage input.
  // Resolving a derived owner does not prove the constructor protocol or
  // authorize class emission; actual heritage evaluation remains obligatory.
  [[nodiscard]] static std::variant<ClassTreeContext, ClassContextFailure>
  ResolveConstructor(const corpus::AbcFile&, const abc::Header&,
                     const abc::MetadataIndex&, const abc::MethodLookup&,
                     const analysis::MethodRoleIndex&, ClassCreator creator,
                     analysis::OpId creation, RouteInputIdentity);
  // Fresh unchanged creator and its occurrence inventory. Recheck the actual
  // DEFINEMETHOD owner, key occurrence, fixed prototype and native signature.
  // This prepares a body only; moving the definition into a class expression
  // still requires the surrounding class escape/effect projection.
  [[nodiscard]] static std::variant<ClassTreeContext, ClassContextFailure>
  ResolveDefinedMember(const corpus::AbcFile&, const abc::Header&,
                       const abc::MetadataIndex&, const abc::MethodLookup&,
                       const analysis::MethodRoleIndex&,
                       const analysis::FunctionCreationSites&,
                       ClassCreator creator, analysis::OpId definition,
                       abc::ClassMethodKind kind, RouteInputIdentity,
                       FamilySourceDestination destination = FamilySourceDestination::kUnspecified);
  // The record has checked the installation's actual prototype key. Join
  // the cleanup proof with the resolved file occurrence, without a new CFG.
  [[nodiscard]] static std::optional<ClassTreeContext> ResolvePrivateMember(
      const CreationTreeContext&, const PrivateMemberCreation&, std::optional<std::u16string> name);
  static std::optional<ClassTreeContext> PrivateTemplate(RouteInputIdentity, abc::EntityOffset creator,
      abc::EntityOffset target, const PrivateNamePreparation&, const PrivateMethodSignature&);
  const PrivateTemplateSite* TemplateSite() const { return std::get_if<PrivateTemplateSite>(&site_); }
  [[nodiscard]] std::optional<abc::CodeOffset> UnresolvedMemberKey() const {
    if (const auto* member = DefinedMember())
      if (const auto* installation = std::get_if<PrivateMemberInstallation>(&member->definition))
        return installation->computed_key;
    return {};
  }
  [[nodiscard]] std::optional<std::pair<abc::EntityOffset, abc::CodeOffset>> PrivateFieldOwner() const {
    if (const auto* method = TemplateSite()) return std::pair{method->creator, method->class_site};
    if (occurrence_) return std::pair{Site().creator, Site().pc};
    if (const auto* constructor = Constructor()) return std::pair{constructor->creator, constructor->pc};
    if (const auto* member = DefinedMember()) {
      if (const auto* location = std::get_if<PrivateMemberInstallation>(&member->definition))
        return std::pair{member->function.creator, location->class_site};
      const auto& live = std::get<LiveClassMember>(member->definition);
      if (live.private_depth) return std::pair{member->function.creator, live.class_site};
    }
    return std::nullopt;
  }
  const ClassDefinedMember* DefinedMember() const { return std::get_if<ClassDefinedMember>(&site_); }
  abc::ClassMethodKind MemberKind() const {
    if (const auto* method = TemplateSite()) return method->kind;
    if (const auto* defined = DefinedMember()) return defined->kind;
    if (const auto* buffered = std::get_if<analysis::ClassMethodSite>(&site_)) return buffered->kind;
    return abc::ClassMethodKind::kOrdinary;
  }
  abc::ClassPlacement Placement() const {
    if (const auto* method = TemplateSite()) return method->placement;
    return DefinedMember() ? DefinedMember()->placement : Site().placement;
  }
  const ClassConstructorSite* Constructor() const { return std::get_if<ClassConstructorSite>(&site_); }
  abc::EntityOffset Target() const {
    if (const auto* method = TemplateSite()) return method->target;
    if (const auto* ctor = Constructor()) return ctor->target;
    return DefinedMember() ? DefinedMember()->function.target : Site().target;
  }
  std::uint32_t Length() const {
    if (const auto* method = TemplateSite()) return method->length;
    if (const auto* ctor = Constructor()) return ctor->creation.length;
    return DefinedMember() ? DefinedMember()->function.creation.length.value : Site().length;
  }
  [[nodiscard]] const RouteInputIdentity& Identity() const { return identity_; }
  [[nodiscard]] const analysis::ClassMethodSite& Site() const { return std::get<analysis::ClassMethodSite>(site_); }
  [[nodiscard]] abc::MethodPosition Position() const { return position_; }
  [[nodiscard]] std::optional<analysis::ClassSiteId> Occurrence() const { return occurrence_; }
  [[nodiscard]] const abc::FrameLayout& Frame() const { return frame_; }
  [[nodiscard]] std::u16string_view Name() const { return name_; }
  [[nodiscard]] bool ArkLiteralName() const { return spelling_ == Spelling::kQuoted; }
  [[nodiscard]] bool ApproximateMethodName() const { return spelling_ == Spelling::kApproximate; }
  [[nodiscard]] CallableKind Callable() const { return callable_; }
  [[nodiscard]] const ConcurrentMetadata* Concurrent() const { return concurrent_.get(); }
  [[nodiscard]] bool MayHavePrivateGeneratorBody() const {
    return callable_ == CallableKind::kMethod && MemberKind() == abc::ClassMethodKind::kOrdinary &&
        (DefinedMember() || (occurrence_ && Site().creation.kind == abc::ClassKind::kOrdinary));
  }
  [[nodiscard]] Strictness Mode() const { return Strictness::kStrict; }
  [[nodiscard]] std::size_t AllocatedBytes() const {
    return sizeof(*this) + (name_.capacity() + 1) * sizeof(char16_t) +
        (concurrent_ ? sizeof(ConcurrentMetadata) : 0);
  }
  // Constructor only: the creator's stored instance initializer occupies this
  // slot of the class-creation environment (depth 0 at constructor entry).
  // The slot's privacy is a separate class-tree obligation.
  [[nodiscard]] std::optional<analysis::LexicalSlot> InstanceInitializer() const { return instance_initializer_; }
 private:
  friend class VerifiedFunction;
  [[nodiscard]] static ClassTreeContext PrivateConstructor(
      RouteInputIdentity, abc::EntityOffset creator, abc::EntityOffset target,
      const PrivateClassSignature&);
  ClassTreeContext() = default;
  std::optional<analysis::LexicalSlot> instance_initializer_;
  RouteInputIdentity identity_;
  std::variant<analysis::ClassMethodSite, ClassConstructorSite, ClassDefinedMember, PrivateTemplateSite> site_;
  abc::MethodPosition position_;
  std::optional<analysis::ClassSiteId> occurrence_;
  abc::FrameLayout frame_;
  CallableKind callable_ = CallableKind::kMethod;
  enum class Spelling : std::uint8_t { kExact, kQuoted, kApproximate };
  Spelling spelling_ = Spelling::kExact;
  static bool CanApproximateMethodName(std::u16string_view key, std::u16string_view runtime,
      abc::ClassPlacement, SourceContract, FamilySourceDestination);
  std::unique_ptr<ConcurrentMetadata> concurrent_;
  std::u16string name_;
};
}  // namespace abcd::source
#endif
