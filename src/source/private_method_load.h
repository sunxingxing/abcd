// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PRIVATE_METHOD_LOAD_H_
#define ABCD_SOURCE_PRIVATE_METHOD_LOAD_H_

#include <algorithm>
#include <span>

#include "abcd/abc/method_body.h"
#include "abcd/analysis/lexical.h"
#include "abcd/analysis/private_property.h"
#include "function_context.h"
#include "function_file.h"

namespace abcd::source {
// The caller resolves the captured frame. The brand and template must
// belong to that allocation, including when a nested closure reads them.
[[nodiscard]] inline std::optional<analysis::PrivateMethodLoad> ResolvePrivateMethodLoad(
    const analysis::PrivateNameWindow& window, std::span<const PrivateMethodSignature> methods,
    const CapturedPrivateAccess& use) {
  if (!use.method_load || window.instance_brand != use.cell.slot ||
      use.action != analysis::PrivateFieldAction::kRead) return {};
  const auto slot = use.method_load->address.slot.value;
  const auto found = std::ranges::lower_bound(methods, slot, {},
      [](const auto& entry) { return entry.slot.value; });
  if (found == methods.end() || found->slot.value != slot ||
      found->placement != abc::ClassPlacement::kPrototype ||
      found->kind != abc::ClassMethodKind::kOrdinary) return {};
  return use.method_load;
}

enum class TemplateProjection { kApplied, kContext, kBody };

// Apply only to a freshly decoded working body. Discard it on failure.
[[nodiscard]] inline TemplateProjection ProjectPrivateMethodLoads(abc::MethodBody& body,
    const FunctionContext* context, std::span<const analysis::PrivateFieldSite> private_fields) {
  // Preserve the original throwing brand check. The capture proof
  // established an unobserved accumulator carried to this exact load.
  // Its verified, immutable template value now comes from that check.
  for (const auto& field : private_fields) {
    if (!field.method_load) {
      if (field.field.kind != analysis::PrivateMemberKind::kField) return TemplateProjection::kContext;
      continue;
    }
    const auto& load = *field.method_load;
    if (!context || context->PrivateFieldOwner() != std::pair{field.field.creator, field.field.creation} ||
        field.field.kind != analysis::PrivateMemberKind::kInstanceMethod ||
        field.action != analysis::PrivateFieldAction::kRead ||
        field.field.ordinal != load.address.slot.value) return TemplateProjection::kContext;
    auto site = std::ranges::lower_bound(body.instructions,load.pc,
        [](auto left, auto right) { return left < right; },&abc::BodyInstruction::offset);
    if (site == body.instructions.end() || site->offset != load.pc) return TemplateProjection::kBody;
    const auto decoded_load = analysis::LiftLexicalInstruction(site->decoded,context->Frame().registers);
    const auto* lexical = std::get_if<analysis::LexicalLoad>(&decoded_load);
    if (!lexical || lexical->address.depth != load.address.depth || lexical->address.slot != load.address.slot)
      return TemplateProjection::kBody;
    const auto size = site->decoded.size;
    site->decoded = {};
    site->decoded.opcode = abc::Opcode::kNOP;
    site->decoded.size = size;
  }
  return TemplateProjection::kApplied;
}
}  // namespace abcd::source
#endif
