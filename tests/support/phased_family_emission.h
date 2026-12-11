// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TESTS_PHASED_FAMILY_EMISSION_H_
#define ABCD_TESTS_PHASED_FAMILY_EMISSION_H_

#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string_view>
#include <source_location>

#include "../../src/source/family_emission.h"
#include "abcd/source/module_enclosure.h"
#include "instruction_positions.h"

namespace abcd::test {
// Exercise the actual record-to-common-family bridge, including retained
// segment coordinates. A direct family draft alone cannot expose old bridge
// callable restrictions or dropped receipts.
inline void CheckPhasedFamilyEmission(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites& functions,
    const analysis::ClassMethodSites& classes, analysis::ClassSiteId site,
    source::RouteInputIdentity identity, std::string_view expected, const source::GlobalScope* scope = nullptr) {
  using namespace source;
  const auto check = [](bool ok) { if (!ok) std::abort(); };
  const FamilyDestination destination{Strictness::kStrict, scope, FunctionFragment::kClassMember};
  auto prepared = PreparedFamily::PrepareClass(file, header, index, lookup, roles,
      functions, classes, site, identity, destination);
  check(std::holds_alternative<PreparedFamily>(prepared));
  auto family = std::get<PreparedFamily>(std::move(prepared));
  check(family.Family().members.size() == 1);
  const auto receipt = family.Receipt(family.Family().root);
  check(receipt.coverage == Coverage::kIncomplete && receipt.stage == SourceStage::kTreeVerified);
  std::ostringstream denied;
  const auto misplaced = family.PrintDraft({Strictness::kStrict, nullptr}, denied);
  check(std::get<FamilyPrepareError>(std::get<FamilyPrepareFailure>(misplaced).cause) == FamilyPrepareError::kPlacement);
  check(denied.str().empty());
  if (scope && scope->module_enclosure) {
    const auto refuse = [&](const GlobalScope* target) {
      std::ostringstream rejected;
      const auto result = family.PrintDraft({Strictness::kStrict, target, FunctionFragment::kClassMember}, rejected);
      check(std::holds_alternative<FamilyPrepareFailure>(result) && rejected.str().empty());
    };
    refuse(nullptr);
    GlobalScope names_only{};
    names_only.import_bindings = scope->module_enclosure->Names();
    names_only.import_names = scope->module_enclosure->SortedNames();
    refuse(&names_only);
    GlobalScope shadowed = *scope;
    shadowed.class_binding = scope->module_enclosure->Names().front();
    refuse(&shadowed);
    auto wrong_owner = scope->module_enclosure->Owner(); ++wrong_owner.value;
    const auto foreign = std::get<ModuleEnclosure>(ModuleEnclosure::Build(file, header,
        scope->module_enclosure->Context(), identity, wrong_owner));
    GlobalScope wrong = *scope; wrong.module_enclosure = &foreign;
    refuse(&wrong);
    auto forged = family.Family();
    check(forged.members[0].record.has_value());
    ++forged.members[0].record->value;
    check(std::get<FamilyEnclosureFailure>(VerifyFamilyDestination(forged, scope)).kind == FamilyEnclosureError::kModuleBinding);
    forged.members[0].record.reset();
    check(std::get<FamilyEnclosureFailure>(VerifyFamilyDestination(forged, scope)).kind == FamilyEnclosureError::kMissingModuleContext);
  }
  std::ostringstream output;
  auto published = FamilyEmission::Write(std::move(family), destination, output, {});
  check(std::holds_alternative<FamilyEmission>(published));
  const auto& emission = std::get<FamilyEmission>(published);
  check(output.str() == expected);
  check(emission.Receipts().size() == 1 && emission.Receipts()[0].coverage == Coverage::kComplete &&
      emission.Receipts()[0].stage == SourceStage::kPrinted && !ValidateRouteReceipt(emission.Receipts()[0]));
  const auto& member = emission.Family().Family().members[0];
  if (scope && scope->module_enclosure) {
    const auto& binding = emission.Positions().members[0].module_binding;
    check(binding && binding->record == scope->module_enclosure->Context().record() &&
        binding->owner == scope->module_enclosure->Owner());
  }
  check(member.sources.has_value() && member.abi.has_value());
  CheckInstructionPositions(member.tree, *member.sources, emission.Positions().members[0], emission.Positions().functions[0]);
  const auto limited = PreparedFamily::PrepareClass(file, header, index, lookup, roles,
      functions, classes, site, identity, destination, {0, 0});
  check(std::get<FamilyPrepareError>(std::get<FamilyPrepareFailure>(limited).cause) == FamilyPrepareError::kResourceLimit);
  auto old = identity; old.contract = static_cast<SourceContract>(0);
  check(std::holds_alternative<FamilyPrepareFailure>(PreparedFamily::PrepareClass(
      file, header, index, lookup, roles, functions, classes, site, old, destination)));
}
}  // namespace abcd::test
#endif
