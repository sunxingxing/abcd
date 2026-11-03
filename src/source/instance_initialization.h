#ifndef ABCD_SOURCE_INSTANCE_INITIALIZATION_H_
#define ABCD_SOURCE_INSTANCE_INITIALIZATION_H_

#include <variant>

#include "abcd/abc/frame_layout.h"
#include "abcd/abc/method_body.h"
#include "abcd/analysis/lexical.h"

namespace abcd::source {
enum class InstanceInitializationError : std::uint8_t {
  kPrefix, kLoad, kCall, kReceiver, kAccumulator, kReentry, kDuplicate
};
// Base class constructor whose class creator stored its instance initializer
// in depth-0 `slot` of the constructor's closure environment (es2panda
// function.cpp: CALLINIT at base-constructor entry). Requires the entry
// prefix to be register moves and rest-parameter copies only, then exactly `LDLEXVAR 0, slot;
// CALLRUNTIME.CALLINIT imm, vThis` (interpreter-inl.cpp:1499, CALLTHIS0
// semantics) with the frame's this, a following instruction that does not
// read the accumulator, no branch or handler entering at or before the call,
// and no other load of the slot. Both instructions become NOPs of the same
// size: native field initialization happens at exactly this point of
// [[Construct]], before any constructor statement. Returns the call's index.
// O(instructions + registers), no retained allocation beyond the caller's body.
[[nodiscard]] std::variant<std::size_t, InstanceInitializationError> ProjectInstanceInitialization(
    abc::MethodBody& body, const abc::FrameLayout& frame, analysis::LexicalSlot slot);
// Derived class constructor (es2panda: CALLINIT right after each super call).
// Every direct super call (SUPERCALLTHISRANGE, wide, SUPERCALLSPREAD,
// SUPERCALLFORWARDALLARGS) must be followed only by register moves of its
// result (STA/LDA/MOV, at most 16 tracked registers) and at most one
// `THROW.IFSUPERNOTCORRECTCALL 1` (the this-binding check), then
// `LDLEXVAR 0, slot; CALLRUNTIME.CALLINIT imm, vR` with vR holding the
// result, with no branch target,
// try boundary or handler inside that window, an instruction after it that
// does not read the accumulator, and no other load of the slot. Native
// `super()` binds this and then initializes fields (ECMA-262 SuperCall
// steps 9-10) at exactly that point, so each pair becomes NOPs. Returns the
// number of projected calls. O(instructions + tries + handlers).
[[nodiscard]] std::variant<std::size_t, InstanceInitializationError> ProjectDerivedInstanceInitialization(
    abc::MethodBody& body, analysis::LexicalSlot slot);
}  // namespace abcd::source
#endif
