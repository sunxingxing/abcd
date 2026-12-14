// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_MODULE_STORE_PLAN_H_
#define ABCD_SOURCE_MODULE_STORE_PLAN_H_

#include <string>
#include <vector>

namespace abcd::source {
// Ark ambient variables accept the first store without a TDZ check, but
// reads of ambient declarations resolve globally. Readable slots therefore
// keep a private lexical mirror and publish writes to a distinct export.
struct ModuleStorePlan {
  std::string hole;
  std::vector<std::string> exports;
};
}  // namespace abcd::source
#endif
