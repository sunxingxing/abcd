// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/abc/control_transfer.h"
#include "abcd/ir/control_flow.h"

namespace abcd::analysis {
// A return and a throw both end the normal block. Event projections still
// distinguish successful completion from the exceptional path before commit.
constexpr ir::NormalPath ProjectNormalPath(abc::ControlTransfer transfer) {
  using Transfer = abc::ControlTransfer;
  switch (transfer) {
    case Transfer::kJump:
      return ir::NormalPath::kJump;
    case Transfer::kBranch:
      return ir::NormalPath::kBranch;
    case Transfer::kFallthrough:
      return ir::NormalPath::kFallthrough;
    case Transfer::kSuspend:
      return ir::NormalPath::kSuspend;
    case Transfer::kReturn:
    case Transfer::kThrow:
      return ir::NormalPath::kTerminal;
  }
  return ir::NormalPath::kTerminal;
}
}  // namespace abcd::analysis
