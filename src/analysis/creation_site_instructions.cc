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
      instruction_counts_(std::move(other.instruction_counts_)) {}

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
    const abc::MetadataIndex& index, SemanticBudget budget) {
  try {
    if (header.kind != abc::AbcKind::kDynamic || !std::holds_alternative<abc::DynamicLayout>(header.layout) ||
        file.Size() != header.file_size || file.CheckReadConsistency()) return {};

    CreationSiteInstructions result(file, header, index);
    const auto charge = [&](std::size_t count, std::size_t width) {
      if (count > budget.bytes / width) return false;
      budget.bytes -= count * width;
      return true;
    };
    if (!charge(1, sizeof(result))) return {};
    const auto work = [&](std::uint64_t count) {
      if (count > budget.work) return false;
      budget.work -= count;
      return true;
    };
    if (charge(index.methods.size(), sizeof(std::uint32_t))) {
      result.instruction_counts_.resize(index.methods.size());
      if (!charge(result.instruction_counts_.capacity() - index.methods.size(), sizeof(std::uint32_t))) return {};
    }
    const auto append = [&](auto& rows, const auto& row) {
      if (rows.size() == rows.capacity()) {
        // A sparse census owns only creation sites. On growth both buffers
        // and the decoder scratch are live. Defer to the ordinary index
        // scan if geometric growth cannot be admitted.
        constexpr std::size_t kGrowth = 2;
        const auto old = rows.capacity();
        if (old > rows.max_size() / kGrowth || !work(rows.size())) return false;
        const auto capacity = old == 0 ? 1 : old * kGrowth;
        if (!charge(capacity, sizeof(row))) return false;
        rows.reserve(capacity);
        if (!charge(rows.capacity() - capacity, sizeof(row))) return false;
        budget.bytes += old * sizeof(row);
      }
      rows.push_back(row);
      return true;
    };
    for (const auto& method : index.methods) {
      if (!work(1)) return {};
      if (!method.code) continue;
      if (!work(method.code->instruction_bytes)) return {};
      std::uint32_t instruction_count = 0;
      const auto frame_size = static_cast<std::uint64_t>(method.code->registers) + method.code->arguments;
      const auto failure = abc::VisitMethodInstructions(
          file, header.profile, *method.code, {budget.bytes},
          [&](const abc::BodyInstruction& instruction, std::size_t scratch,
              std::size_t& decoder_limit) {
            if (!work(1)) return false;
            ++instruction_count;
            const bool roles_supported = VisitMethodRoleUses(method.offset, instruction.decoded,
                [&](MethodRoleUse use) {
                  if (!charge(scratch, 1) || !append(result.role_uses_, use)) return false;
                  budget.bytes += scratch;
                  decoder_limit = budget.bytes;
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
            if (!charge(scratch, 1)) return false;
            if (function_action && !append(result.functions_,
                FunctionSiteInstruction{method.offset, instruction.offset, *function_action}))
              return false;
            if (class_action && !append(result.classes_,
                ClassSiteInstruction{method.offset, instruction.offset, *class_action, frame_size}))
              return false;
            budget.bytes += scratch;
            decoder_limit = budget.bytes;
            return true;
          });
      if (failure) return {};
      if (!result.instruction_counts_.empty())
        result.instruction_counts_[&method - index.methods.data()] = instruction_count;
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
