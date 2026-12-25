// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace abcd::arm64 {

enum class ExceptionLevel : std::uint8_t { kEL0, kEL1, kEL2, kEL3 };
enum class DataPrivilege : std::uint8_t { kUnprivileged, kPrivileged };

// Snapshot supplied at the memory event. effective_nv is the low two
// effective nested virtualization controls, not raw HCR_EL2 register bits.
// el0_in_host describes ELIsInHost(EL0), even when executing at EL2.
struct AccessContext {
  ExceptionLevel level;
  std::uint8_t effective_nv;
  bool el0_in_host;
  bool has_uao;  // FEAT_UAO, User Access Override.
  bool pstate_uao;

  // Select the permissions to consult. No translation, permission decision,
  // tag check or fault is implied by the selected privilege.
  constexpr DataPrivilege ResolveDataPrivilege(bool unprivileged_request) const {
    if (level == ExceptionLevel::kEL0) return DataPrivilege::kUnprivileged;
    if (!unprivileged_request || (has_uao && pstate_uao))
      return DataPrivilege::kPrivileged;
    if (level == ExceptionLevel::kEL1 && (effective_nv & 3) != 3)
      return DataPrivilege::kUnprivileged;
    if (level == ExceptionLevel::kEL2 && el0_in_host)
      return DataPrivilege::kUnprivileged;
    return DataPrivilege::kPrivileged;
  }
};

}  // namespace abcd::arm64
