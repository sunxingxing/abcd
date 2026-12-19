// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/creation_site_instructions.h"

#include <cstring>
#include <new>
#include "abcd/abc/instruction.h"
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "abcd/corpus/abc_file.h"
#include "method_role_uses.h"
#include "../parallel_ranges.h"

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
  return CollectIndexed(file, header, index, saved, capture, 1);
}

std::optional<CreationSiteInstructions> CreationSiteInstructions::CollectIndexed(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    std::string_view stored, std::string* output, unsigned workers) {
  try {
    if (output) output->clear();
    if (header.kind != abc::AbcKind::kDynamic || !std::holds_alternative<abc::DynamicLayout>(header.layout) ||
        file.Size() != header.file_size || file.CheckReadConsistency()) return {};

    const auto method_count = index.methods.size();
    std::vector<std::uint32_t> counts(method_count);
    const auto scan = [&](CreationSiteInstructions& result, std::size_t first, std::size_t last,
                          std::string_view saved, std::string* capture) {
      // Native words are private to this engine fingerprint. For each coded
      // method store the instruction count, site count and increasing PCs.
      const bool replay = !saved.empty();
      const auto pop = [&](std::uint32_t& value) {
        if (saved.size() < sizeof(value)) return false;
        std::memcpy(&value, saved.data(), sizeof(value));
        saved.remove_prefix(sizeof(value));
        return true;
      };
      for (auto pos = first; pos < last; ++pos) {
        const auto& method = index.methods[pos];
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
              instruction_count > bytes.size() || count > instruction_count) return false;
          std::size_t next = 0;
          for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t pc;
            if (!pop(pc) || pc < next || pc >= bytes.size()) return false;
            const auto decoded = abc::DecodeInstruction(bytes.subspan(pc), header.profile);
            const auto* instruction = std::get_if<abc::DecodedInstruction>(&decoded);
            const auto before = sites();
            if (!instruction || !instruction->size || instruction->size > bytes.size() - pc ||
                !collect(abc::CodeOffset{pc}, *instruction) || (sites() == before && instruction->opcode != abc::Opcode::kGETPROPITERATOR)) return false;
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
          if (failure) return false;
          if (capture) {
            std::memcpy(capture->data() + start, &instruction_count, sizeof(instruction_count));
            std::memcpy(capture->data() + start + sizeof(instruction_count), &count, sizeof(count));
          }
        }
        const auto position = static_cast<std::uint32_t>(pos);
        counts[pos] = instruction_count;
        if (enumerates) result.property_enumeration_methods_.push_back(abc::MethodPosition{position});
      }
      return saved.empty();
    };
    // A replay has one variable-length cursor. Fresh scans of a snapshot
    // have independent method boundaries and can write counts in place.
    const auto ranges = abcd::detail::RangeCount(method_count,
        stored.empty() && !file.Snapshot().empty() ? workers : 1u);
    CreationSiteInstructions result(file, header, index);
    if (ranges == 1) {
      if (!scan(result, 0, method_count, stored, output)) return {};
    } else {
      struct Part {
        CreationSiteInstructions sites;
        std::string bytes;
        bool valid = false;
      };
      std::vector<Part> parts;
      parts.reserve(ranges);
      for (std::size_t i = 0; i < ranges; ++i)
        parts.push_back({CreationSiteInstructions(file, header, index), {}, false});
      abcd::detail::VisitRanges(method_count, ranges, [&](std::size_t i, std::size_t first, std::size_t last) {
        auto& part = parts[i];
        part.valid = scan(part.sites, first, last, {}, output ? &part.bytes : nullptr);
      });
      for (const auto& part : parts) if (!part.valid) return {};
      // One ordered concatenation preserves all method and PC order,
      // including the exact serialization used by the sequential reader.
      const auto merge = [&](auto member) {
        auto& rows = result.*member;
        std::size_t total = 0;
        for (auto& part : parts) {
          const auto n = (part.sites.*member).size();
          if (n > rows.max_size() - total) throw std::length_error("creation sites");
          total += n;
        }
        rows.reserve(total);
        for (auto& part : parts) {
          auto& local = part.sites.*member;
          rows.insert(rows.end(), local.begin(), local.end());
          std::remove_reference_t<decltype(local)>{}.swap(local);
        }
      };
      merge(&CreationSiteInstructions::functions_);
      merge(&CreationSiteInstructions::classes_);
      merge(&CreationSiteInstructions::role_uses_);
      merge(&CreationSiteInstructions::property_enumeration_methods_);
      if (output) for (const auto& part : parts) output->append(part.bytes);
    }
    if (file.CheckReadConsistency()) return {};
    result.instruction_counts_ = std::move(counts);
    return result;
  } catch (const std::bad_alloc&) {
    return {};
  } catch (const std::length_error&) {
    return {};
  }
}

}  // namespace abcd::analysis
