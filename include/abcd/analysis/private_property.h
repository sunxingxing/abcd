// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_PRIVATE_PROPERTY_H_
#define ABCD_ANALYSIS_PRIVATE_PROPERTY_H_

#include <cstdint>
#include <optional>
#include <span>
#include <variant>

#include "abcd/abc/class_buffer.h"
#include "abcd/abc/instruction.h"
#include "abcd/abc/method_body.h"
#include "abcd/abc/register_access.h"
#include "abcd/analysis/define_instruction.h"
#include "abcd/analysis/lexical.h"
#include "abcd/analysis/value_kinds.h"

namespace abcd::analysis {
struct PrivateNameRef {
  std::uint8_t inline_cache;
  std::uint16_t level;
  std::uint16_t slot;
};
struct PrivateLoad { PrivateNameRef name; };
struct PrivateStore {
  PrivateNameRef name;
  abc::RegisterId object;
};
struct PrivateHas { PrivateNameRef name; };
struct CreatePrivateNames {
  std::uint16_t fields;
  abc::PoolIndex methods;
  bool operator==(const CreatePrivateNames&) const = default;
};
enum class PrivatePropertyError {
  kUnsupportedOpcode,
  kMalformedInstruction,
  kRegisterRange
};
using PrivatePropertyResult = std::variant<PrivateLoad, PrivateStore,
    PrivateHas, CreatePrivateNames, PrivatePropertyError>;
// Retains a raw event while its class and lexical slot are unproved.
using PrivateNameOperation = std::variant<PrivateLoad, PrivateStore,
    PrivateHas, CreatePrivateNames, DefinePrivateProperty>;

// The caller proves the actual slot window is hidden from ordinary entry and
// capture accesses before passing this premise for the unchanged method. The
// lifter checks the exact PC and wire operands. Native class placement and
// ordinary/exceptional execution still need their own proof.
struct PrivateInstallationSite {
  abc::CodeOffset pc;
  CreatePrivateNames operation;
};

enum class PrivateFieldAction : std::uint8_t { kRead, kWrite, kHas, kDefine };
// Identity within the unchanged file. A different class creation can have
// the same lexical address, and a class instantiated twice has distinct keys
// at runtime. Source ownership must still select the actual class instance.
enum class PrivateMemberKind : std::uint8_t { kField, kInstanceMethod };
struct PrivateFieldId {
  abc::EntityOffset creator;
  abc::CodeOffset creation;
  // Field ordinal or the verified instance method slot within this owner.
  std::uint16_t ordinal;
  PrivateMemberKind kind = PrivateMemberKind::kField;
  bool operator==(const PrivateFieldId&) const = default;
};
// Borrowed class-owner premise at an exact working instruction, in order.
// A field requires a live symbol. An instance method requires both the
// brand read and its proven method load. Neither follows from spelling.
struct PrivateMethodLoad {
  abc::CodeOffset pc;
  LexicalAddress address;
};
struct PrivateFieldSite {
  abc::CodeOffset pc;
  LexicalAddress address;
  PrivateFieldId field;
  PrivateFieldAction action;
  std::optional<PrivateMethodLoad> method_load = {};
};
struct BoundPrivateField {
  PrivateFieldId field;
  LexicalAddress address;
  PrivateFieldAction action;
  // Writes and definitions have an explicit receiver and take the value from acc.
  std::optional<abc::RegisterId> object;
};

// The v7 private-name identity is resolved through the current lexical env at
// (level, slot). These fields are not a source spelling or class-member proof.
// Load/has read and replace acc; store reads acc as value and a register as
// object, preserves acc on normal completion. Creation preserves acc without
// reading it and writes the current lexical environment's slots. This is ISA
// decoding only. Slot state, class ownership and language effects stay separate.
[[nodiscard]] PrivatePropertyResult LiftPrivateProperty(
    const abc::DecodedInstruction& instruction, std::uint64_t frame_size);

enum class PrivateNameWindowError { kInput, kUnprovedFirstHole, kSlotRange };
struct PrivateNameWindow {
  LexicalSlot first;
  std::uint16_t fields;
  std::uint16_t methods;
  std::optional<LexicalSlot> instance_brand;
};
// The caller supplies the verified current local frame and its slot domains
// at this instruction's Before. The pinned runtime starts at the first Hole
// and writes field symbols, materialized methods, then the optional instance
// brand. This location proof does not authorize erasing writes or consuming
// the slots as private syntax. Later slots can contain live values the caller
// must preserve.
[[nodiscard]] std::variant<PrivateNameWindow, PrivateNameWindowError> ProvePrivateNameWindow(
    CreatePrivateNames, const abc::PrivateClassBuffer&, const PushEnvironment&,
    std::span<const ValueKinds> before);
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_PRIVATE_PROPERTY_H_
