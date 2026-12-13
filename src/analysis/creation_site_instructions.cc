// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/creation_site_instructions.h"

#include <new>
#include <stdexcept>
#include <utility>

#include "abcd/corpus/abc_file.h"
#include "method_role_uses.h"

namespace abcd::analysis {

CreationSiteInstructions::CreationSiteInstructions(CreationSiteInstructions&& other) noexcept
    : file_(std::exchange(other.file_, nullptr)), header_(other.header_), index_(other.index_),
      functions_(std::move(other.functions_)), classes_(std::move(other.classes_)),
      role_uses_(std::move(other.role_uses_)),
      instruction_counts_(std::move(other.instruction_counts_)),
      property_enumeration_methods_(std::move(other.property_enumeration_methods_)) {}

std::variant<FunctionSiteAction, CreationError> LiftFunctionSiteAction(
    const abc::DecodedInstruction& instruction) {
  const auto object = LiftObjectCreation(instruction);
  if (const auto* buffered = std::get_if<BufferedObjectCreation>(&object))
    return FunctionSiteAction{*buffered};
  const auto function = LiftFunctionCreation(instruction);
  if (const auto* creation = std::get_if<FunctionCreation>(&function))
    return FunctionSiteAction{*creation};
  return std::get<CreationError>(function);
}

bool CreationSiteInstructions::Matches(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index) const {
  return file_ == &file && header_ == &header && index_ == &index;
}

std::optional<CreationSiteInstructions> CreationSiteInstructions::Collect(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index) {
  try {
    if (header.kind != abc::AbcKind::kDynamic || !std::holds_alternative<abc::DynamicLayout>(header.layout) ||
        file.Size() != header.file_size || file.CheckReadConsistency()) return {};

    CreationSiteInstructions result(file, header, index);
    {
      result.instruction_counts_.resize(index.methods.size());
    }
    const auto append = [&](auto& rows, const auto& row) {
      if (rows.size() == rows.capacity()) {
        // A sparse census owns only creation sites. On growth both buffers
        // and the decoder scratch are live. Defer to the ordinary index
        // scan if geometric growth cannot be admitted.
        constexpr std::size_t kGrowth = 2;
        const auto old = rows.capacity();
        if (old > rows.max_size() / kGrowth) return false;
        const auto capacity = old == 0 ? 1 : old * kGrowth;
        rows.reserve(capacity);
      }
      rows.push_back(row);
      return true;
    };
    for (const auto& method : index.methods) {
      if (!method.code) continue;
      std::uint32_t instruction_count = 0;
      bool enumerates = false;
      const auto frame_size = static_cast<std::uint64_t>(method.code->registers) + method.code->arguments;
      const auto failure = abc::VisitMethodInstructions(
          file, header.profile, *method.code,
          [&](const abc::BodyInstruction& instruction) {
            ++instruction_count;
            enumerates |= instruction.decoded.opcode == abc::Opcode::kGETPROPITERATOR;
            const bool roles_supported = VisitMethodRoleUses(method.offset, instruction.decoded,
                [&](MethodRoleUse use) {
                  if (!append(result.role_uses_, use)) return false;
                  return true;
                });
            if (!roles_supported) return false;
            const auto lifted_function = LiftFunctionSiteAction(instruction.decoded);
            const auto* function_action = std::get_if<FunctionSiteAction>(&lifted_function);
            if (!function_action &&
                std::get<CreationError>(lifted_function) != CreationError::kUnsupportedOpcode)
              return false;
            const auto lifted_class = LiftClassCreation(instruction.decoded);
            const auto* class_action = std::get_if<ClassCreation>(&lifted_class);
            if (!class_action &&
                std::get<CreationError>(lifted_class) != CreationError::kUnsupportedOpcode)
              return false;
            if (!function_action && !class_action) return true;
            if (function_action && !append(result.functions_,
                FunctionSiteInstruction{method.offset, instruction.offset, *function_action}))
              return false;
            if (class_action && !append(result.classes_,
                ClassSiteInstruction{method.offset, instruction.offset, *class_action, frame_size}))
              return false;
            return true;
          });
      if (failure) return {};
      const auto position = static_cast<std::uint32_t>(&method - index.methods.data());
      if (!result.instruction_counts_.empty())
        result.instruction_counts_[position] = instruction_count;
      if (enumerates && !append(result.property_enumeration_methods_, abc::MethodPosition{position})) return {};
    }
    if (file.CheckReadConsistency()) return {};
    return result;
  } catch (const std::bad_alloc&) {
    return {};
  } catch (const std::length_error&) {
    return {};
  }
}

}  // namespace abcd::analysis
