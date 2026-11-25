#include "abcd/analysis/creation_site_instructions.h"

#include <new>
#include <stdexcept>
#include <utility>

#include "abcd/corpus/abc_file.h"

namespace abcd::analysis {

CreationSiteInstructions::CreationSiteInstructions(CreationSiteInstructions&& other) noexcept
    : file_(std::exchange(other.file_, nullptr)), header_(other.header_), index_(other.index_),
      functions_(std::move(other.functions_)), classes_(std::move(other.classes_)) {}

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
        file.Size() != header.file_size || file.CheckUnchanged()) return {};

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
    const auto append = [&](auto& rows, const auto& row) {
      if (rows.size() == rows.capacity()) {
        // A sparse census owns only creation sites. On growth both buffers
        // and the current method body are live. Defer to the ordinary index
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
      const auto before_body = budget.bytes;
      std::size_t body_bytes;
      {
        const auto decoded = abc::DecodeMethodBody(file, header.profile, *method.code, {budget.bytes});
        const auto* body = std::get_if<abc::MethodBody>(&decoded);
        if (!body || !work(body->instructions.size())) return {};
        if (!charge(body->instructions.capacity(), sizeof(abc::BodyInstruction)) ||
            !charge(body->tries.capacity(), sizeof(abc::TryRegion)) ||
            !charge(body->handlers.capacity(), sizeof(abc::CatchHandler))) return {};
        body_bytes = before_body - budget.bytes;
        const auto frame_size = static_cast<std::uint64_t>(method.code->registers) + method.code->arguments;
        for (const auto& instruction : body->instructions) {
          const auto lifted_function = LiftFunctionSiteAction(instruction.decoded);
          if (const auto* action = std::get_if<FunctionSiteAction>(&lifted_function)) {
            if (!append(result.functions_, FunctionSiteInstruction{method.offset, instruction.offset, *action})) return {};
          } else if (std::get<CreationError>(lifted_function) != CreationError::kUnsupportedOpcode) {
            return {};
          }
          const auto lifted_class = LiftClassCreation(instruction.decoded);
          if (const auto* action = std::get_if<ClassCreation>(&lifted_class)) {
            if (!append(result.classes_, ClassSiteInstruction{method.offset, instruction.offset, *action, frame_size})) return {};
          } else if (std::get<CreationError>(lifted_class) != CreationError::kUnsupportedOpcode) {
            return {};
          }
        }
      }
      budget.bytes += body_bytes;
    }
    if (file.CheckUnchanged()) return {};
    return result;
  } catch (const std::bad_alloc&) {
    return {};
  } catch (const std::length_error&) {
    return {};
  }
}

}  // namespace abcd::analysis
