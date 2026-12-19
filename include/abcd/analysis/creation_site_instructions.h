// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_CREATION_SITE_INSTRUCTIONS_H_
#define ABCD_ANALYSIS_CREATION_SITE_INSTRUCTIONS_H_

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "abcd/abc/method_body.h"
#include "abcd/abc/method_lookup.h"
#include "abcd/abc/pool_reference.h"
#include "abcd/analysis/class_creation.h"
#include "abcd/analysis/object_creation.h"
#include "abcd/analysis/semantic_ir.h"

namespace abcd::analysis {

using FunctionSiteAction = std::variant<FunctionCreation, BufferedObjectCreation>;
[[nodiscard]] std::variant<FunctionSiteAction, CreationError> LiftFunctionSiteAction(
    const abc::DecodedInstruction&);

struct FunctionSiteInstruction {
  abc::EntityOffset creator;
  abc::CodeOffset pc;
  FunctionSiteAction action;
};

struct ClassSiteInstruction {
  abc::EntityOffset creator;
  abc::CodeOffset pc;
  ClassCreation action;
  std::uint64_t frame_size;
};

struct MethodRoleUse {
  abc::EntityOffset caller;
  abc::PoolIndex slot;
  abc::PoolEntityKind kind;
};

// A setup-only index of typed creation instructions in one immutable input.
// Decoded bodies are released one at a time. Literal/target resolution and
// semantic validation remain with the consumers, which also own diagnostics.
class CreationSiteInstructions {
 public:
  CreationSiteInstructions(CreationSiteInstructions&&) noexcept;
  [[nodiscard]] static std::optional<CreationSiteInstructions> Collect(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&);
  // Replay only a digest-verified site list for this input and engine.
  // Offsets refer to the original mapped instructions, never serialized IR.
  [[nodiscard]] static std::optional<CreationSiteInstructions> CollectIndexed(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      std::string_view saved, std::string* capture);
  [[nodiscard]] static std::optional<CreationSiteInstructions> CollectIndexed(
      const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&,
      std::string_view saved, std::string* capture, unsigned workers);
  [[nodiscard]] bool Matches(const corpus::AbcFile&, const abc::Header&,
                             const abc::MetadataIndex&) const;
  [[nodiscard]] std::span<const FunctionSiteInstruction> Functions() const { return functions_; }
  [[nodiscard]] std::span<const ClassSiteInstruction> Classes() const { return classes_; }
  [[nodiscard]] std::span<const MethodRoleUse> RoleUses() const { return role_uses_; }
  // Indexed by the exact immutable MetadataIndex method order. A zero count
  // is absent and never authorizes or replaces instruction decoding.
  [[nodiscard]] std::span<const std::uint32_t> InstructionCounts() const { return instruction_counts_; }
  [[nodiscard]] std::span<const abc::MethodPosition> PropertyEnumerationMethods() const { return property_enumeration_methods_; }

 private:
  CreationSiteInstructions(const corpus::AbcFile& file, const abc::Header& header,
                           const abc::MetadataIndex& index)
      : file_(&file), header_(&header), index_(&index) {}
  const corpus::AbcFile* file_;
  const abc::Header* header_;
  const abc::MetadataIndex* index_;
  std::vector<FunctionSiteInstruction> functions_;
  std::vector<ClassSiteInstruction> classes_;
  std::vector<MethodRoleUse> role_uses_;
  std::vector<std::uint32_t> instruction_counts_;
  std::vector<abc::MethodPosition> property_enumeration_methods_;
};

}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_CREATION_SITE_INSTRUCTIONS_H_
