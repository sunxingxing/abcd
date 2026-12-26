// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>
#include <string_view>

namespace abcd::arm64 {
// Scalar data registers whose access cannot select another stack bank,
// change the execution mode or redefine NZCV. Privilege and feature checks
// belong to the target execution environment at the access point.
struct SystemRegister {
  std::uint16_t selector;
  std::string_view name;
  bool writable;
};
consteval std::uint16_t SystemSelector(unsigned op0, unsigned op1, unsigned crn,
                                       unsigned crm, unsigned op2) {
  if (op0 < 2 || op0 > 3 || op1 > 7 || crn > 15 || crm > 15 || op2 > 7)
    throw "invalid system register selector";
  return (op0 << 14) | (op1 << 11) | (crn << 7) | (crm << 3) | op2;
}
inline constexpr auto kNzcvSelector = SystemSelector(3, 3, 4, 2, 0);
inline constexpr SystemRegister kSystemRegisters[] = {
    {SystemSelector(3, 0, 0, 0, 0), "midr_el1", false},
    {SystemSelector(3, 0, 0, 0, 5), "mpidr_el1", false},
    {SystemSelector(3, 0, 0, 0, 6), "revidr_el1", false},
    {SystemSelector(3, 3, 0, 0, 1), "ctr_el0", false},
    {SystemSelector(3, 3, 0, 0, 7), "dczid_el0", false},
    {SystemSelector(3, 3, 4, 4, 0), "fpcr", true},
    {SystemSelector(3, 3, 4, 4, 1), "fpsr", true},
    {SystemSelector(3, 3, 13, 0, 2), "tpidr_el0", true},
    {SystemSelector(3, 3, 13, 0, 3), "tpidrro_el0", true},
    {SystemSelector(3, 3, 14, 0, 0), "cntfrq_el0", true},
    {SystemSelector(3, 3, 14, 0, 1), "cntpct_el0", false},
    {SystemSelector(3, 3, 14, 0, 2), "cntvct_el0", false},
};
constexpr const SystemRegister* DataRegister(std::uint64_t selector) {
  for (const auto& reg : kSystemRegisters)
    if (reg.selector == selector) return &reg;
  return nullptr;
}
static_assert([] {
  for (const auto& reg : kSystemRegisters)
    if (reg.selector == kNzcvSelector || DataRegister(reg.selector) != &reg)
      return false;
  return true;
}());
}  // namespace abcd::arm64
