// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/abc/class_buffer.h"

#include <limits>
#include <stdexcept>

namespace abcd::abc {
namespace {
std::optional<ClassMethodKind> MethodKind(LiteralTag tag) {
  switch (tag) {
    case LiteralTag::kMethod:
      return ClassMethodKind::kOrdinary;
    case LiteralTag::kGetter:
      return ClassMethodKind::kGetter;
    case LiteralTag::kSetter:
      return ClassMethodKind::kSetter;
    case LiteralTag::kGeneratorMethod:
      return ClassMethodKind::kGenerator;
    case LiteralTag::kAsyncGeneratorMethod:
      return ClassMethodKind::kAsyncGenerator;
    default:
      return std::nullopt;
  }
}
bool Scalar(const LiteralEntry& entry) {
  if (entry.tag == LiteralTag::kString)
    return std::holds_alternative<EntityOffset>(entry.value);
  const auto* bits = std::get_if<LiteralBits>(&entry.value);
  if (!bits) return false;
  switch (entry.tag) {
    case LiteralTag::kBoolean:
      return bits->value <= 1;
    case LiteralTag::kInteger:
      return bits->value <= UINT32_MAX;
    case LiteralTag::kDouble:
    case LiteralTag::kAccessor:
    case LiteralTag::kNull:
      return true;
    default:
      return false;
  }
}
std::variant<ClassMethod, ClassBufferError> DecodeMethod(
    const LiteralEntry& value, ClassMethodKind kind, const LiteralEntry* affiliate) {
  const auto* target = std::get_if<EntityOffset>(&value.value);
  if (!target) return ClassBufferError::kValue;
  if (!affiliate || affiliate->tag != LiteralTag::kMethodAffiliate) return ClassBufferError::kAffiliate;
  const auto* length = std::get_if<LiteralBits>(&affiliate->value);
  if (!length || length->value > UINT16_MAX) return ClassBufferError::kAffiliate;
  return ClassMethod{*target, kind, static_cast<std::uint16_t>(length->value)};
}
}  // namespace
std::variant<ClassBuffer, ClassBufferError> DecodeClassBuffer(
    const LiteralArray& literals, ClassBufferBudget budget) {
  return DecodeClassLiteral(literals, ClassKind::kOrdinary, budget);
}
std::variant<ClassBuffer, ClassBufferError> DecodeClassLiteral(
    const LiteralArray& literals, ClassKind kind, ClassBufferBudget budget) {
  if (kind != ClassKind::kOrdinary && kind != ClassKind::kSendable) return ClassBufferError::kShape;
  auto entries = std::span<const LiteralEntry>(literals.entries);
  std::optional<EntityOffset> field_types;
  switch (kind) {
    case ClassKind::kOrdinary: break;
    case ClassKind::kSendable: {
      if (entries.empty() || entries.back().tag != LiteralTag::kLiteralArray)
        return ClassBufferError::kShape;
      const auto* target = std::get_if<EntityOffset>(&entries.back().value);
      if (!target || target->value < kDynamicHeaderSize)
        return ClassBufferError::kValue;
      field_types = *target;
      entries = entries.first(entries.size() - 1);
      break;
    }
  }
  if (entries.empty() || entries.back().tag != LiteralTag::kInteger)
    return ClassBufferError::kShape;
  const auto* split = std::get_if<LiteralBits>(&entries.back().value);
  if (!split || split->value > UINT32_MAX) return ClassBufferError::kSplit;
  try {
    ClassBuffer result;
    result.kind = kind;
    result.field_types = field_types;
    // Each member has at least key/value; method+affiliate consumes one extra
    // entry. Upper-bound reserve avoids reallocations and quadratic growth.
    constexpr std::size_t kPairEntries = 2;
    const auto capacity = (entries.size() - 1) / kPairEntries;
    if (capacity > budget.bytes / sizeof(ClassProperty))
      return ClassBufferError::kResourceLimit;
    result.properties.reserve(capacity);
    if (result.properties.capacity() > budget.bytes / sizeof(ClassProperty))
      return ClassBufferError::kResourceLimit;
    const auto end = entries.size() - 1;
    for (std::size_t i = 0; i < end;) {
      const auto& key = entries[i++];
      if (!Scalar(key) ||
          (key.tag != LiteralTag::kString && key.tag != LiteralTag::kInteger &&
           key.tag != LiteralTag::kDouble))
        return ClassBufferError::kKey;
      if (i == end) return ClassBufferError::kShape;
      const auto& value = entries[i++];
      ClassProperty property{result.properties.size() < split->value
                                 ? ClassPlacement::kPrototype
                                 : ClassPlacement::kStatic,
                             key, value};
      if (const auto kind = MethodKind(value.tag)) {
        auto method = DecodeMethod(value, *kind, i < end ? &entries[i] : nullptr);
        if (const auto* error = std::get_if<ClassBufferError>(&method)) return *error;
        property.value = std::get<ClassMethod>(method);
        ++i;
      } else if (!Scalar(value))
        return ClassBufferError::kValue;
      result.properties.push_back(property);
    }
    if (split->value > result.properties.size())
      return ClassBufferError::kSplit;
    return result;
  } catch (const std::bad_alloc&) {
    return ClassBufferError::kResourceLimit;
  } catch (const std::length_error&) {
    return ClassBufferError::kResourceLimit;
  }
}
std::variant<PrivateClassBuffer, ClassBufferError> DecodePrivateClassBuffer(
    const LiteralArray& literals, ClassBufferBudget budget) {
  const auto& entries = literals.entries;
  if (entries.empty()) return PrivateClassBuffer{};
  if (entries.back().tag != LiteralTag::kInteger) return ClassBufferError::kShape;
  constexpr std::size_t kTemplateEntries = 2;
  const auto end = entries.size() - 1;
  if (end % kTemplateEntries != 0) return ClassBufferError::kShape;
  const auto count = end / kTemplateEntries;
  const auto* instance = std::get_if<LiteralBits>(&entries.back().value);
  if (!instance || instance->value > count || instance->value > UINT32_MAX)
    return ClassBufferError::kSplit;
  try {
    PrivateClassBuffer result;
    result.instance_methods = static_cast<std::uint32_t>(instance->value);
    if (count > budget.bytes / sizeof(ClassMethod)) return ClassBufferError::kResourceLimit;
    result.methods.reserve(count);
    if (result.methods.capacity() > budget.bytes / sizeof(ClassMethod)) return ClassBufferError::kResourceLimit;
    for (std::size_t i = 0; i < end; i += kTemplateEntries) {
      const auto kind = MethodKind(entries[i].tag);
      if (!kind) return ClassBufferError::kValue;
      const auto decoded = DecodeMethod(entries[i], *kind, &entries[i + 1]);
      if (const auto* error = std::get_if<ClassBufferError>(&decoded)) return *error;
      result.methods.push_back(std::get<ClassMethod>(decoded));
    }
    return result;
  } catch (const std::bad_alloc&) {
    return ClassBufferError::kResourceLimit;
  } catch (const std::length_error&) {
    return ClassBufferError::kResourceLimit;
  }
}
}  // namespace abcd::abc
