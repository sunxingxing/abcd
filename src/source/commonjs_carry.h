// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_COMMONJS_CARRY_H_
#define ABCD_SOURCE_COMMONJS_CARRY_H_

#include "abcd/source/record_module_context.h"
#include "function_context.h"

namespace abcd::source {
// CommonJS has no module enclosure. Its checked loader wrapper is a
// JavaScript function, so descendants can use private loop cells without
// acquiring any module binding or ArkTS placement permissions.
inline bool CommonJsCarryRoot(const FunctionContext* root, const RecordModuleContext* context,
                              const corpus::AbcFile& file, abc::EntityOffset record,
                              FamilySourceDestination destination = FamilySourceDestination::kUnspecified) {
  // A retained class starts its own family. Its verified method is itself
  // a JavaScript function, as are the closures created by the method.
  if (destination == FamilySourceDestination::kCommonJs && root && root->ClassContext() &&
      root->Identity().contract == SourceContract::kLanguageSourceV10 &&
      root->ModuleDomain() == analysis::ModuleDomain::kOrdinary)
    return context && context->CommonJsOwner(file, record);
  const auto* entry = root ? root->EntryContext() : nullptr;
  return entry && entry->Kind() == RecordEntryKind::kCommonJs &&
      entry->Identity().contract == SourceContract::kLanguageSourceV10 &&
      context && context->CommonJsOwner(file, record);
}
}  // namespace abcd::source
#endif
