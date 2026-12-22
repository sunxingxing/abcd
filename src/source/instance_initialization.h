// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_INSTANCE_INITIALIZATION_H_
#define ABCD_SOURCE_INSTANCE_INITIALIZATION_H_

#include <memory>
#include <string>
#include <variant>

#include "abcd/abc/frame_layout.h"
#include "abcd/abc/method_body.h"
#include "abcd/abc/method_lookup.h"
#include "abcd/analysis/environment_index.h"
#include "abcd/analysis/private_property.h"
#include "abcd/analysis/semantic_ir.h"

namespace abcd::analysis { struct EnvironmentFlow; }
namespace abcd::source {
enum class CallableKind : std::uint8_t;
enum class PrivateFieldInitializationError : std::uint8_t {
  kInput, kBinding, kReceiver, kOrder, kResourceLimit, kWorkLimit
};
struct PrivateFieldInitializationSite {
  abc::CodeOffset pc;
  analysis::LexicalAddress address;
};
// The proof compares method-relative pool slots. Only the file owner can
// supply their UTF-16 values before printing a declaration.
struct PrivateFieldString {
  abc::PoolIndex value;
  std::shared_ptr<const std::u16string> text;
};
using PrivateFieldLiteral = std::variant<analysis::SpecialValue, analysis::IntegerLiteral,
    analysis::Float64Bits, PrivateFieldString>;
struct PrivateFieldDeclaration {
  std::uint16_t ordinal;
  PrivateFieldLiteral value;
};
struct PrivateFieldInitialization {
  std::vector<PrivateFieldInitializationSite> sites;
  // Separate from source fields. Only inert work may precede an implicit
  // native brand installation on the fresh receiver.
  std::vector<abc::CodeOffset> brand_sites;
  bool brand_before_effects = true;
  std::vector<analysis::LexicalSlot> order;
  // Source fragment only. Published class syntax independently needs the
  // binding lifetime and the enclosing class's members and effects.
  std::vector<PrivateFieldDeclaration> declarations;
};

// The creator owns the supplied field window and the distance from the
// initializer's captured environment to that class allocation. Prove the
// frame and receiver of each field event and a common Commit order on every
// normal return. This does not prove call ownership or relocate other effects.
[[nodiscard]] std::variant<PrivateFieldInitialization, PrivateFieldInitializationError>
ProvePrivateFieldInitialization(const abc::MethodBody&, abc::ProfileId, const abc::FrameLayout&,
    const analysis::PrivateNameWindow&, analysis::CapturedDepth);

enum class InstanceInitializationError : std::uint8_t {
  kPrefix, kLoad, kCall, kReceiver, kAccumulator, kReentry, kDuplicate,
  kResourceLimit, kWorkLimit, kReceiverObservation
};
// Base class constructor whose class creator stored its instance initializer
// in depth-0 `slot` of the constructor's closure environment (es2panda
// function.cpp: CALLINIT at base-constructor entry). Requires the entry
// prefix to be acyclic, pure, and unobservable before field initialization
// (register moves, pure literal/constant default-parameter checks/copies,
// and rest-parameter copies only), then `LDLEXVAR 0, slot;
// CALLRUNTIME.CALLINIT imm, vThis` (interpreter-inl.cpp:1499, CALLTHIS0
// semantics) with the frame's this, a dead accumulator result, no branch or
// handler entering from or across the call, and no other load of the slot.
// Returns the call's instruction index without modifying the source body.
[[nodiscard]] std::variant<std::size_t, InstanceInitializationError> FindBaseInstanceInitialization(
    const abc::MethodBody& body, const abc::FrameLayout& frame, analysis::LexicalSlot slot, abc::ProfileId = abc::ProfileId::kDynamic2400);
// The caller must retain the returned call boundary when the prefix
// observes other objects. This proof does not authorize hoisting fields.
[[nodiscard]] std::variant<std::size_t, InstanceInitializationError> FindOrderedBaseInitialization(
    const abc::MethodBody&, const abc::FrameLayout&, analysis::LexicalSlot, abc::ProfileId);
// A complete private class may commute the field call across a prefix with
// externally visible effects only if the fresh receiver cannot be observed
// there. The class still has to prove that its field definitions are latent
// until that receiver becomes observable.
enum class BaseInitializationPrefix : std::uint8_t { kInert, kUnobservedReceiver };
struct BaseInitializationCall {
  std::uint32_t instruction;
  analysis::LexicalDepth load_depth;
  abc::CodeOffset pc;
  analysis::LexicalSlot slot;
  bool needs_private_field_order = false;
};
// The creator proves the slot's ownership. A derived constructor still has
// to prove the initialization at each successful super in its own body.
struct DerivedInitializerSlot { analysis::LexicalSlot slot; };
using PrivateConstructorInitialization = std::variant<BaseInitializationCall, DerivedInitializerSlot>;
struct CapturedBaseInitializer {
  abc::MethodPosition constructor;
  abc::FrameLayout frame;
  BaseInitializationCall call;
};
[[nodiscard]] std::variant<BaseInitializationCall, InstanceInitializationError>
ProveBaseInstanceInitialization(const abc::MethodBody&, const abc::FrameLayout&, analysis::LexicalSlot, abc::ProfileId, BaseInitializationPrefix);
// Reuse the original, unexposed lexical environment of a captured template.
[[nodiscard]] std::variant<BaseInitializationCall, InstanceInitializationError>
ProveCapturedBaseInitializer(const abc::MethodBody&, const abc::FrameLayout&, abc::ProfileId, BaseInitializationPrefix,
    const analysis::EnvironmentFlow&, std::span<const analysis::SemanticInstruction>);
[[nodiscard]] bool ApplyBaseInstanceInitialization(abc::MethodBody&, const BaseInitializationCall&);
// The caller must own a successful FindBaseInstanceInitialization result for
// this unchanged body and provide the native fields that replace the call.
[[nodiscard]] bool ApplyBaseInstanceInitialization(abc::MethodBody&, std::size_t call);
// The existing source owner may erase the pair after proving that it is
// replaced by native field initialization, before any constructor statement.
[[nodiscard]] std::variant<std::size_t, InstanceInitializationError> ProjectInstanceInitialization(
    abc::MethodBody& body, const abc::FrameLayout& frame, analysis::LexicalSlot slot, abc::ProfileId = abc::ProfileId::kDynamic2400);
// Derived class constructor (es2panda: CALLINIT right after each super call).
// Every direct super call (SUPERCALLTHISRANGE, wide, SUPERCALLSPREAD,
// SUPERCALLFORWARDALLARGS) must be followed only by register moves of its
// result (STA/LDA/MOV, at most 16 tracked registers) and at most one
// `THROW.IFSUPERNOTCORRECTCALL 1` (the this-binding check), then
// `LDLEXVAR 0, slot; CALLRUNTIME.CALLINIT imm, vR` with vR holding the
// result, with no branch target,
// try boundary or handler inside that window, a dead accumulator result,
// and no other load of the slot. Native
// `super()` binds this and then initializes fields (ECMA-262 SuperCall
// steps 9-10) at exactly that point, so each pair becomes NOPs. Returns the
// the number of projected calls.
[[nodiscard]] std::variant<std::size_t, InstanceInitializationError> ProjectDerivedInstanceInitialization(
    abc::MethodBody& body, analysis::LexicalSlot slot);
[[nodiscard]] std::variant<std::size_t, InstanceInitializationError> ProjectDerivedInstanceInitialization(
    abc::MethodBody&, const abc::FrameLayout&, analysis::LexicalSlot, abc::ProfileId);
[[nodiscard]] std::variant<std::size_t, InstanceInitializationError> ProjectPrivateInstanceInitialization(
    abc::MethodBody&, const abc::FrameLayout&, const PrivateConstructorInitialization&, CallableKind,
    analysis::LexicalSlot, abc::ProfileId);
}  // namespace abcd::source
#endif
