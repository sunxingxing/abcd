// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_prototype.h"
#include "abcd/abc/string_entity.h"
#include "../analysis/value_phi.h"
#include "../analysis/value_flow.h"
#include "../analysis/value_edits.h"
#include <new>
#include <stdexcept>
namespace abcd::source {
std::variant<bool, abc::MetadataError> ResolvePrototypeKey(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::EntityOffset method, abc::PoolIndex key) {
  const auto resolved = abc::ResolvePoolReference(file,header,index,method,key,abc::PoolEntityKind::kString);
  const auto* pool = std::get_if<abc::PoolReference>(&resolved);
  if (!pool) return std::get<abc::MetadataError>(resolved);
  const auto text = abc::ReadEncodedStringEntity(file, header, pool->offset);
  const auto* spelling = std::get_if<abc::EncodedStringView>(&text);
  if (!spelling) return std::get<abc::MetadataError>(text);
  return IsClassPrototypeKey(spelling->text);
}
bool CheckPrototypeKey(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::EntityOffset method, abc::PoolIndex key) {
  const auto result = ResolvePrototypeKey(file, header, index, method, key);
  const auto* valid = std::get_if<bool>(&result);
  return valid && *valid;
}

bool HasClassPrototypeKey(const ClassPrototypeRead& site, ExpressionConstants constants,
    std::span<const std::u16string> names, std::span<const std::u16string> texts) {
  const auto id = site.key.value_or(site.read);
  if (id.value >= constants.operations.size()) return false;
  const auto& constant = constants.operations[id.value];
  if (site.key) {
    const auto* text = std::get_if<TextId>(&constant);
    return text && text->value < constants.text_count && text->value < texts.size() &&
        IsClassPrototypeKey(std::u16string_view{texts[text->value]});
  }
  const auto* name = std::get_if<NameId>(&constant);
  return name && name->value < constants.name_count && name->value < names.size() &&
      IsClassPrototypeKey(std::u16string_view{names[name->value]});
}
std::variant<ClassPrototypeReads, ClassPrototypeError> FindClassPrototypeReads(
    const analysis::ValueProgram& graph) {
  using namespace analysis;
  using Error = ClassPrototypeError;
  try {
    std::optional<ValueIdentities> identities;
    if (graph.phases.empty()) {
      if (const auto error = CheckNormalValueFlow(graph)) {
        if (*error == ValueAvailabilityError::kResourceLimit) return Error::kResourceLimit;
        if (*error == ValueAvailabilityError::kWorkLimit) return Error::kWorkLimit;
        return Error::kFlow;
      }
      auto analyzed = AnalyzeValueIdentities(graph);
      if (const auto* error = std::get_if<ValueSimplifyError>(&analyzed)) {
        if (*error == ValueSimplifyError::kResourceLimit) return Error::kResourceLimit;
        if (*error == ValueSimplifyError::kWorkLimit) return Error::kWorkLimit;
        return Error::kFlow;
      }
      identities.emplace(std::get<ValueIdentities>(std::move(analyzed)));

    }
    // Phased graphs keep pure register copies; producers are copy roots.
    const auto producer = [&](ValueId value) -> std::optional<OpId> {
      const auto root = identities ? identities->canonical[value.value] : CopyRoot(graph, value);
      const auto* origin = std::get_if<OpResult>(&graph.values[root.value].origin);
      return origin ? std::optional<OpId>{origin->op} : std::nullopt;
    };
    ClassPrototypeReads result;
    result.reads.reserve(graph.ops.size());
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      if (op.life != ValueLife::kLive || !op.result) continue;
      const bool computed = std::holds_alternative<ValuePropertyRead>(op.operation);
      if (!computed && (!std::holds_alternative<ValueNamedRead>(op.operation) ||
          std::get<ValueNamedRead>(op.operation).lookup != PropertyLookup::kObject)) continue;
      std::optional<OpId> base, key;
      for (std::uint32_t j = 0; j < op.use_count; ++j) {
        const auto& use = graph.uses[op.first_use.value + j];
        const auto* value = std::get_if<ValueId>(&use.operand);
        if (!value) continue;
        if (use.role == OperandRole::kBase) base = producer(*value);
        if (use.role == OperandRole::kKey) key = producer(*value);
      }
      if (!base || !std::holds_alternative<ValueClassCreation>(graph.ops[base->value].operation)) continue;
      if (computed && (!key || (!std::holds_alternative<ValueString>(graph.ops[key->value].operation) || std::get<ValueString>(graph.ops[key->value].operation).kind != PoolTextKind::kString))) continue;
      result.reads.push_back({OpId{static_cast<std::uint32_t>(i)}, *base, computed ? key : std::nullopt});
    }
    return result;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}
