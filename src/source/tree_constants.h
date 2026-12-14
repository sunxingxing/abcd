// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_TREE_CONSTANTS_H_
#define ABCD_SOURCE_TREE_CONSTANTS_H_

#include "abcd/abc/string_entity.h"
#include "expression_constants.h"

namespace abcd::source {
struct TreeConstants {
  abc::EntityOffset method;
  analysis::IrRevision value_revision;
  analysis::CfgRevision cfg_revision;
  std::vector<std::u16string> names;
  std::vector<std::u16string> texts;
  std::vector<ExpressionConstant> operations;
  std::optional<TextId> number_type_text;
  std::vector<ConstantProperty> properties;
  // Borrow the object installations prepared for this same value revision.
  const ObjectDescriptorPlan* object_descriptors = nullptr;
  std::vector<NameId> object_keys;
  [[nodiscard]] ExpressionConstants View() const {
    ExpressionConstants result{operations, names.size(), texts.size(), number_type_text, properties};
    result.object_descriptors = object_descriptors;
    result.object_keys = object_keys;
    return result;
  }
};
enum class TreeConstantError : std::uint8_t {
  kElementName, kResourceLimit, kWorkLimit, kObjectLiteral, kLexicalName, kSignatureLiteral, kGuardName
};
using TreeConstantResult = std::variant<TreeConstants, TreeConstantError, abc::MetadataError>;
// Same-file metadata/graph precondition. Sort/deduplicate pool slots, then
// resolved entities: aliasing slots do not reread/copy the same string once per
// instruction. Ordinary named access keeps the existing element-key refusal.
// Guard spellings are read only for the caller's explicit guard projection.
// Supply named_guards only after proving JavaScript output grammar for the
// destination. The source contract supplies semantic premises, independent of
// the destination's grammar.
[[nodiscard]] TreeConstantResult ResolveTreeConstants(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::EntityOffset method,
    const analysis::ValueProgram& graph,
    std::span<const SignatureConstant> signature = {},
    std::span<const analysis::OpId> named_guards = {},
    const ObjectDescriptorPlan* object_descriptors = nullptr);
// Pre-construction name reservations only. No expression, signature or
// class body is authorized by this set of referenced global names.
using GlobalReadNames = std::variant<std::vector<std::u16string>, TreeConstantError, abc::MetadataError>;
[[nodiscard]] GlobalReadNames ResolveGlobalReadNames(const corpus::AbcFile&, const abc::Header&,
    const abc::MetadataIndex&, abc::EntityOffset, const analysis::ValueProgram&);
struct NamedTdzConstantsResolved {};
// A late checked capture edge may admit additional named guards after syntax
// resolution. Append only those sorted distinct guard IDs, preserving all
// existing NameIds/TextIds. Refusal aborts construction of this draft.
[[nodiscard]] std::variant<NamedTdzConstantsResolved, TreeConstantError, abc::MetadataError> ResolveNamedTdzConstants(
    const corpus::AbcFile&, const abc::Header&, const abc::MetadataIndex&, abc::EntityOffset method,
    const analysis::ValueProgram&, std::span<const analysis::OpId> guards,
    std::span<ExpressionConstant> operations, std::vector<std::u16string>& texts);
}  // namespace abcd::source
#endif
