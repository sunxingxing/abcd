// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SRC_ABC_REGISTER_VALIDATION_H_
#define ABCD_SRC_ABC_REGISTER_VALIDATION_H_

#include "abcd/abc/instruction.h"

namespace abcd::abc {
// Same checks as GetRegisterAccesses, without retaining any windows.
[[nodiscard]] bool ValidRegisterAccesses(const DecodedInstruction& instruction,
                                         std::uint64_t frame_size);
}  // namespace abcd::abc
#endif
