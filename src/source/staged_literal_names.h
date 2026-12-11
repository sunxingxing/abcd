// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_STAGED_LITERAL_NAMES_H_
#define ABCD_SOURCE_STAGED_LITERAL_NAMES_H_

#include <algorithm>
#include <string_view>
#include "expression_constants.h"
#include "literal_plan.h"
#include "object_descriptor_file.h"

namespace abcd::source {
// A verified native aggregate already owns its own-definition events. For
// remaining statements, constants and the no-escape interval certify that Set
// updates existing writable data properties. Sort the buffer keys once.
template<class Step, class Admit>
bool CheckStagedLiteralNames(const LiteralPlan& plan,
    std::span<const std::optional<analysis::OpId>> native_objects, ExpressionConstants constants,
    std::span<const std::u16string> names, Step step, Admit admit) {
  for (const auto& object : plan.objects) {
    step(1);
    if (object.form != LiteralForm::kStatements || ArrayOwnsStagedObject(plan, object)) continue;
    if (!native_objects.empty()) {
      if (object.allocation.value >= native_objects.size()) return false;
      if (native_objects[object.allocation.value]) continue;
    }
    // Indexed commits publish only as independently verified native arrays,
    // never the buffered-object assignment projection checked below.
    if (object.indexed_first) continue;
    if (object.allocation.value >= constants.operations.size()) return false;
    const auto* buffer = std::get_if<AggregateConstant>(&constants.operations[object.allocation.value]);
    if (!buffer || buffer->kind != AggregateKind::kObject || buffer->first > constants.properties.size() ||
        buffer->count > constants.properties.size() - buffer->first) return false;
    std::vector<std::u16string_view> keys;
    admit(buffer->count, sizeof(std::u16string_view)); keys.reserve(buffer->count);
    admit(keys.capacity() - buffer->count, sizeof(std::u16string_view));
    const auto add_key = [&](std::uint32_t i) {
      const auto& property = constants.properties[buffer->first + i];
      if (property.key.value >= constants.name_count || property.key.value >= names.size() ||
          std::holds_alternative<BufferedAccessorConstant>(property.value)) return false;
      if (const auto* value = std::get_if<TreeLiteral>(&property.value);
          value && std::holds_alternative<UndefinedLiteral>(*value)) return false;
      keys.push_back(names[property.key.value]);
      return true;
    };
    // A verified member installation may replace a buffered data key with an
    // accessor. Only a key still backed by its own buffer slot after that
    // private installation interval can be updated via native assignment.
    std::span<const ObjectDescriptor> descriptors;
    if (const auto* plan = constants.object_descriptors)
      descriptors = plan->state.properties;
    const auto first = std::lower_bound(descriptors.begin(), descriptors.end(), object.allocation,
        [&](const auto& property, auto allocation) { step(1); return property.allocation < allocation; });
    if (first != descriptors.end() && first->allocation == object.allocation) {
      for (auto at = first; at != descriptors.end() && at->allocation == object.allocation; ++at) {
        step(1);
        const auto* ordinal = std::get_if<BufferPropertyIndex>(&at->value);
        if (!ordinal) continue;
        if (ordinal->value >= buffer->count || !add_key(ordinal->value)) return false;
      }
    } else {
      for (std::uint32_t i = 0; i < buffer->count; ++i) {
        step(1);
        if (!add_key(i)) return false;
      }
    }
    const auto less = [&](std::u16string_view a, std::u16string_view b) {
      step(std::min(a.size(), b.size()) + 1); return a < b;
    };
    std::sort(keys.begin(), keys.end(), less);
    for (std::uint32_t i = 0; i < object.count; ++i) {
      step(1); const auto id = plan.definitions[object.first + i];
      if (id.value >= constants.operations.size()) return false;
      const auto* name = std::get_if<NameId>(&constants.operations[id.value]);
      if (!name || name->value >= constants.name_count || name->value >= names.size() || !std::binary_search(keys.begin(), keys.end(), names[name->value], less)) return false;
    }
  }
  return true;
}
}  // namespace abcd::source
#endif
