// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/creation_site_instructions.h"

#include <cstring>
#include <new>
#include "abcd/abc/instruction.h"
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
  return CollectIndexed(file, header, index, {}, nullptr);
}

std::optional<CreationSiteInstructions> CreationSiteInstructions::CollectIndexed(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    std::string_view saved, std::string* capture) {
  try {
    // Native words are private to this engine fingerprint. For each coded
    // method store the instruction count, site count and increasing PCs.
    const bool replay = !saved.empty();
    if (capture) capture->clear();
    const auto pop = [&](std::uint32_t& value) {
      if (saved.size() < sizeof(value)) return false;
      std::memcpy(&value, saved.data(), sizeof(value));
      saved.remove_prefix(sizeof(value));
      return true;
    };
    if (header.kind != abc::AbcKind::kDynamic || !std::holds_alternative<abc::DynamicLayout>(header.layout) ||
        file.Size() != header.file_size || file.CheckReadConsistency()) return {};

    CreationSiteInstructions result(file, header, index);
    {
      result.instruction_counts_.resize(index.methods.size());
    }
    for (const auto& method : index.methods) {
      if (!method.code) continue;
      std::uint32_t instruction_count = 0;
      bool enumerates = false;
      const auto frame_size = static_cast<std::uint64_t>(method.code->registers) + method.code->arguments;
      const auto collect = [&](abc::CodeOffset pc, const abc::DecodedInstruction& decoded) {
        enumerates |= decoded.opcode == abc::Opcode::kGETPROPITERATOR;
        if (!VisitMethodRoleUses(method.offset, decoded, [&](MethodRoleUse use) {
              result.role_uses_.push_back(use);
              return true;
            })) return false;
        const auto function = LiftFunctionSiteAction(decoded);
        if (const auto* action = std::get_if<FunctionSiteAction>(&function))
          result.functions_.push_back({method.offset, pc, *action});
        else if (std::get<CreationError>(function) != CreationError::kUnsupportedOpcode)
          return false;
        const auto klass = LiftClassCreation(decoded);
        if (const auto* action = std::get_if<ClassCreation>(&klass))
          result.classes_.push_back({method.offset, pc, *action, frame_size});
        else if (std::get<CreationError>(klass) != CreationError::kUnsupportedOpcode)
          return false;
        return true;
      };
      const auto sites = [&] {
        return result.functions_.size() + result.classes_.size() + result.role_uses_.size();
      };
      std::uint32_t count = 0;
      if (replay) {
        const auto bytes = file.View(method.code->instruction_offset.value, method.code->instruction_bytes);
        if (!pop(instruction_count) || !pop(count) || instruction_count == 0 ||
            instruction_count > bytes.size() || count > instruction_count) return {};
        std::size_t next = 0;
        for (std::uint32_t i = 0; i < count; ++i) {
          std::uint32_t pc;
          if (!pop(pc) || pc < next || pc >= bytes.size()) return {};
          const auto decoded = abc::DecodeInstruction(bytes.subspan(pc), header.profile);
          const auto* instruction = std::get_if<abc::DecodedInstruction>(&decoded);
          const auto before = sites();
          if (!instruction || !instruction->size || instruction->size > bytes.size() - pc ||
              !collect(abc::CodeOffset{pc}, *instruction) || (sites() == before && instruction->opcode != abc::Opcode::kGETPROPITERATOR)) return {};
          next = pc + instruction->size;
        }
      } else {
        const auto start = capture ? capture->size() : 0;
        if (capture) capture->append(2 * sizeof(count), 0);
        const auto failure = abc::VisitMethodInstructions(file, header.profile, *method.code,
            [&](const abc::BodyInstruction& instruction) {
              ++instruction_count;
              const auto before = sites();
              if (!collect(instruction.offset, instruction.decoded)) return false;
              if (capture && (sites() != before || instruction.decoded.opcode == abc::Opcode::kGETPROPITERATOR)) {
                const std::uint32_t pc = instruction.offset.value;
                capture->append(reinterpret_cast<const char*>(&pc), sizeof(pc));
                ++count;
              }
              return true;
            });
        if (failure) return {};
        if (capture) {
          std::memcpy(capture->data() + start, &instruction_count, sizeof(instruction_count));
          std::memcpy(capture->data() + start + sizeof(instruction_count), &count, sizeof(count));
        }
      }
      const auto position = static_cast<std::uint32_t>(&method - index.methods.data());
      if (!result.instruction_counts_.empty())
        result.instruction_counts_[position] = instruction_count;
      if (enumerates) result.property_enumeration_methods_.push_back(abc::MethodPosition{position});
    }
    if (!saved.empty() || file.CheckReadConsistency()) return {};
    return result;
  } catch (const std::bad_alloc&) {
    return {};
  } catch (const std::length_error&) {
    return {};
  }
}

}  // namespace abcd::analysis
