// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/analysis/ordinary_call.h"

namespace abcd::analysis {
// One array carrier is one evaluated operand, regardless of its length.
// RangeCallSemantics describes ordinary calls only. The source contract
// must separately authorize the ISA-layout interpretation.
constexpr bool ValidReceiverForm(CallArgumentForm form, std::uint32_t arguments,
                                 RangeCallSemantics range = RangeCallSemantics::kCommon) {
  return range == RangeCallSemantics::kCommon &&
         (form == CallArgumentForm::kRegisters ||
          (form == CallArgumentForm::kApplyArray && arguments == 1));
}

constexpr bool ValidOrdinaryForm(RangeCallSemantics range,
                                 CallArgumentForm form = CallArgumentForm::kRegisters) {
  return form == CallArgumentForm::kRegisters &&
         (range == RangeCallSemantics::kCommon || range == RangeCallSemantics::kIsaLayout);
}
}  // namespace abcd::analysis
