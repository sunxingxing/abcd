#ifndef ABCD_SOURCE_FUNCTION_CONTEXT_H_
#define ABCD_SOURCE_FUNCTION_CONTEXT_H_

#include "creation_tree_context.h"
#include "class_initializer_call.h"

namespace abcd::analysis { struct SemanticInstruction; }
namespace abcd::source {
enum class RecordEntryKind : std::uint8_t { kModule, kCommonJs };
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
               analysis::BufferedObjectCreation> creation;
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
  CallableKind Callable() const { return CallableKind::kFunction; }
  Strictness Mode() const { return Strictness::kStrict; }
  std::size_t AllocatedBytes() const { return sizeof(*this); }
  std::uint64_t Work() const { return 0; }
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
  explicit FunctionContext(ClassTreeContext value) : context_(std::move(value)) {}
  explicit FunctionContext(CreationTreeContext value) : context_(std::move(value)) {}
  explicit FunctionContext(EntryTreeContext value) : context_(std::move(value)) {}
  const ObjectDefinedMember* ObjectDefinition() const {
    const auto* context = std::get_if<CreationTreeContext>(&context_);
    return context ? context->ObjectDefinition() : nullptr;
  }
  const EntryTreeContext* EntryContext() const { return std::get_if<EntryTreeContext>(&context_); }
  bool IsModuleEntry() const {
    const auto* entry = EntryContext();
    return entry && entry->Kind() == RecordEntryKind::kModule;
  }
  const ClassTreeContext* ClassContext() const { return std::get_if<ClassTreeContext>(&context_); }
  const std::optional<ClassInitializerOccurrence>& InitializerSite() const { return initializer_; }
  bool HasClassCaptureRoot() const { return ClassContext() || InitializerSite(); }
  const analysis::ClassMethodSite* ClassSite() const {
    const auto* context = std::get_if<ClassTreeContext>(&context_);
    return context && !context->Constructor() && !context->DefinedMember() ? &context->Site() : nullptr;
  }
  const analysis::FunctionCreationSite* CreationSite() const {
    if (const auto* owner = ClassContext(); owner && owner->DefinedMember()) return &owner->DefinedMember()->function;
    const auto* context = std::get_if<CreationTreeContext>(&context_);
    return context ? &context->Site() : nullptr;
  }
  const ClassConstructorSite* ConstructorSite() const {
    const auto* context = ClassContext(); return context ? context->Constructor() : nullptr;
  }
  abc::EntityOffset Target() const {
    if (const auto* context = ClassContext()) return context->Target();
    if (const auto* context = EntryContext()) return context->Target();
    return std::get<CreationTreeContext>(context_).Site().target;
  }
  std::uint32_t Length() const {
    if (const auto* context = ClassContext()) return context->Length();
    if (const auto* entry = EntryContext())
      return entry->Kind() == RecordEntryKind::kModule ? 0 : entry->Frame().parameters;
    return CreationSite()->creation.length.value;
  }
  const RouteInputIdentity& Identity() const {
    return std::visit([](const auto& context) -> const RouteInputIdentity& { return context.Identity(); }, context_);
  }
  abc::MethodPosition Position() const {
    return std::visit([](const auto& context) { return context.Position(); }, context_);
  }
  const abc::FrameLayout& Frame() const {
    return std::visit([](const auto& context) -> const abc::FrameLayout& { return context.Frame(); }, context_);
  }
  std::u16string_view Name() const {
    return std::visit([](const auto& context) { return context.Name(); }, context_);
  }
  analysis::ModuleDomain ModuleDomain() const {
    if (const auto* site = ConstructorSite()) return site->creation.kind == abc::ClassKind::kSendable ? analysis::ModuleDomain::kSendable : analysis::ModuleDomain::kOrdinary;
    if (const auto* site = ClassSite()) return site->creation.kind == abc::ClassKind::kSendable ? analysis::ModuleDomain::kSendable : analysis::ModuleDomain::kOrdinary;
    return analysis::ModuleDomain::kOrdinary;
  }
  const ConcurrentMetadata* Concurrent() const { const auto* context=std::get_if<CreationTreeContext>(&context_);return context?context->Concurrent():nullptr; }
  CallableKind Callable() const { return std::visit([](const auto& c) { return c.Callable(); }, context_); }
  Strictness Mode() const { return std::visit([](const auto& c) { return c.Mode(); }, context_); }
  FunctionOccurrence Occurrence() const;
  std::size_t AllocatedBytes() const { return std::visit([](const auto& c) { return c.AllocatedBytes(); }, context_); }
  std::uint64_t Work() const { return std::visit([](const auto& c) { return c.Work(); }, context_); }
 private:
  friend struct ClassInitializerContextAccess;
  FunctionContext(CreationTreeContext value, ClassInitializerOccurrence initializer)
      : context_(std::move(value)), initializer_(initializer) {}
  std::variant<ClassTreeContext, CreationTreeContext, EntryTreeContext> context_;
  std::optional<ClassInitializerOccurrence> initializer_;
};
}  // namespace abcd::source
#endif
