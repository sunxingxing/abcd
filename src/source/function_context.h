// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FUNCTION_CONTEXT_H_
#define ABCD_SOURCE_FUNCTION_CONTEXT_H_

#include "creation_tree_context.h"
#include "class_initializer_call.h"

namespace abcd::analysis { struct SemanticInstruction; }
namespace abcd::source {
enum class RecordEntryKind : std::uint8_t { kModule, kCommonJs, kAsyncModule };
constexpr bool IsModuleKind(RecordEntryKind kind) {
  return kind == RecordEntryKind::kModule || kind == RecordEntryKind::kAsyncModule;
}
using PrivateClassOwner = std::pair<abc::EntityOffset, abc::CodeOffset>;
// Snapshot the actual occurrence or loader ABI before proving body inputs.
// A loader entry can match an owner, but cannot match a creation instruction.
struct FunctionOccurrence {
  abc::EntityOffset creator;
  abc::CodeOffset pc;
  std::optional<std::uint32_t> property;
  CallableKind callable;
  Strictness mode;
  abc::FrameLayout frame;
  std::uint32_t length;
  std::variant<RecordEntryKind, analysis::FunctionCreation, analysis::ClassCreation,
               analysis::BufferedObjectCreation, analysis::CreatePrivateNames> creation;
  analysis::ModuleDomain module_domain = analysis::ModuleDomain::kOrdinary;
  bool sendable_function = false;
  std::optional<PrivateClassOwner> private_field_owner{};
  std::optional<SendableDirective> SendableFunction(abc::EntityOffset method) const;
  bool operator==(const FunctionOccurrence&) const = default;
  bool MatchesCreation(const analysis::SemanticInstruction& instruction) const;
};
// The VM invokes a record entry directly. Its frame comes from the loader ABI,
// and only a module entry owns the record's native module binding slots.
class EntryTreeContext {
 public:
  EntryTreeContext(RouteInputIdentity identity, abc::MethodPosition position,
                   abc::EntityOffset target, abc::FrameLayout frame,
                   RecordEntryKind kind = RecordEntryKind::kModule)
      : identity_(identity), position_(position), target_(target), frame_(frame), kind_(kind) {}
  const RouteInputIdentity& Identity() const { return identity_; }
  abc::MethodPosition Position() const { return position_; }
  abc::EntityOffset Target() const { return target_; }
  const abc::FrameLayout& Frame() const { return frame_; }
  RecordEntryKind Kind() const { return kind_; }
  std::u16string_view Name() const { return {}; }
  CallableKind Callable() const {
    return kind_ == RecordEntryKind::kAsyncModule ? CallableKind::kAsyncFunction : CallableKind::kFunction;
  }
  Strictness Mode() const { return Strictness::kStrict; }
  std::size_t AllocatedBytes() const { return sizeof(*this); }
 private:
  RouteInputIdentity identity_;
  abc::MethodPosition position_;
  abc::EntityOffset target_;
  abc::FrameLayout frame_;
  RecordEntryKind kind_;
};
// Only the creation/ABI boundary differs. Every owner uses the same body,
// defaults, CFG, cells, AST correspondence and immutable publication pipeline.
class FunctionContext {
 public:
  explicit FunctionContext(ClassTreeContext value,
      analysis::ModuleDomain inherited_module = analysis::ModuleDomain::kOrdinary)
      : context_(std::move(value)), inherited_module_(inherited_module) {}
  // A verified ordinary child creation inherits the creator's VM module.
  // The family may also prove that this ordinary creation retains the exact
  // captured class frame. Its owner is part of the body occurrence's identity.
  explicit FunctionContext(CreationTreeContext value,
      analysis::ModuleDomain inherited_module = analysis::ModuleDomain::kOrdinary,
      std::optional<PrivateClassOwner> private_owner = {})
      : context_(std::move(value)), inherited_module_(inherited_module), private_owner_(private_owner) {}
  explicit FunctionContext(EntryTreeContext value) : context_(std::move(value)) {}
  const ObjectDefinedMember* ObjectDefinition() const {
    const auto* context = std::get_if<CreationTreeContext>(&context_);
    return context ? context->ObjectDefinition() : nullptr;
  }
  const EntryTreeContext* EntryContext() const { return std::get_if<EntryTreeContext>(&context_); }
  bool IsModuleEntry() const {
    const auto* entry = EntryContext();
    return entry && IsModuleKind(entry->Kind());
  }
  const ClassTreeContext* ClassContext() const { return std::get_if<ClassTreeContext>(&context_); }
  const std::optional<ClassInitializerOccurrence>& InitializerSite() const { return initializer_; }
  std::optional<PrivateClassOwner> PrivateFieldOwner() const {
    if (const auto* klass = ClassContext()) return klass->PrivateFieldOwner();
    if (initializer_ && initializer_->private_class) {
      if (const auto* occurrence = CreationSite())
        return PrivateClassOwner{occurrence->creator, *initializer_->private_class};
    }
    return private_owner_;
  }
  bool HasClassCaptureRoot() const { return ClassContext() || InitializerSite(); }
  const analysis::ClassMethodSite* ClassSite() const {
    const auto* context = std::get_if<ClassTreeContext>(&context_);
    return context && !context->TemplateSite() && !context->Constructor() && !context->DefinedMember() ? &context->Site() : nullptr;
  }
  const analysis::FunctionCreationSite* CreationSite() const {
    if (const auto* owner = ClassContext(); owner && owner->DefinedMember()) return &owner->DefinedMember()->function;
    const auto* context = std::get_if<CreationTreeContext>(&context_);
    return context ? &context->Site() : nullptr;
  }
  const ClassConstructorSite* ConstructorSite() const {
    const auto* context = ClassContext(); return context ? context->Constructor() : nullptr;
  }
  bool IsSendableFunction() const {
    const auto* context = std::get_if<CreationTreeContext>(&context_);
    return context && context->Site().resolved.attributes.sendable;
  }
  abc::EntityOffset Target() const {
    if (const auto* context = ClassContext()) return context->Target();
    if (const auto* context = EntryContext()) return context->Target();
    return std::get<CreationTreeContext>(context_).Site().target;
  }
  std::uint32_t Length() const {
    if (const auto* context = ClassContext()) return context->Length();
    if (const auto* entry = EntryContext())
      return IsModuleKind(entry->Kind()) ? 0 : entry->Frame().parameters;
    return CreationSite()->creation.length.value;
  }
  const RouteInputIdentity& Identity() const {
    return std::visit([](const auto& context) -> const RouteInputIdentity& { return context.Identity(); }, context_);
  }
  abc::MethodPosition Position() const {
    return std::visit([](const auto& context) { return context.Position(); }, context_);
  }
  void ProjectLocalSuper(const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
                         const abc::MethodLookup&, const analysis::FunctionCreationSites&);
  const abc::MethodBody* LocalSuperBody() const { return local_super_ ? &local_super_->body : nullptr; }
  const abc::FrameLayout& Frame() const {
    if (local_super_) return local_super_->frame;
    return std::visit([](const auto& context) -> const abc::FrameLayout& { return context.Frame(); }, context_);
  }
  std::u16string_view Name() const {
    return std::visit([](const auto& context) { return context.Name(); }, context_);
  }
  analysis::ModuleDomain ModuleDomain() const {
    if (IsSendableFunction()) return analysis::ModuleDomain::kSendable;
    if (const auto* site = ConstructorSite(); site && site->creation.kind == abc::ClassKind::kSendable)
      return analysis::ModuleDomain::kSendable;
    if (const auto* site = ClassSite(); site && site->creation.kind == abc::ClassKind::kSendable)
      return analysis::ModuleDomain::kSendable;
    return inherited_module_;
  }
  const ConcurrentMetadata* Concurrent() const {
    if (const auto* context = ClassContext()) return context->Concurrent();
    const auto* context = std::get_if<CreationTreeContext>(&context_);
    return context ? context->Concurrent() : nullptr;
  }
  CallableKind Callable() const { return std::visit([](const auto& c) { return c.Callable(); }, context_); }
  Strictness Mode() const { return std::visit([](const auto& c) { return c.Mode(); }, context_); }
  FunctionOccurrence Occurrence() const;
  std::size_t AllocatedBytes() const { return std::visit([](const auto& c) { return c.AllocatedBytes(); }, context_); }
 private:
  struct LocalSuper { abc::FrameLayout frame; abc::MethodBody body; };
  std::shared_ptr<const LocalSuper> local_super_;
  friend struct ClassInitializerContextAccess;
  FunctionContext(CreationTreeContext value, ClassInitializerOccurrence initializer,
      analysis::ModuleDomain inherited_module)
      : context_(std::move(value)), initializer_(initializer), inherited_module_(inherited_module) {}
  std::variant<ClassTreeContext, CreationTreeContext, EntryTreeContext> context_;
  std::optional<ClassInitializerOccurrence> initializer_;
  analysis::ModuleDomain inherited_module_ = analysis::ModuleDomain::kOrdinary;
  std::optional<PrivateClassOwner> private_owner_;
};
}  // namespace abcd::source
#endif
