// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_DERIVED_FRAME_H_
#define ABCD_SOURCE_DERIVED_FRAME_H_

#include "../analysis/derived_activation.h"

namespace abcd::source {
// Original creation and read sites. Previous denotes the live outer
// binding on first entry and the preceding activation on reentry.
struct DerivedFramePlan {
  struct Child {
    abc::CodeOffset creation;
    abc::EntityOffset target;
    analysis::ActivationReads reads;
  };
  analysis::ActivationProof proof;
  std::vector<Child> children;
};
}  // namespace abcd::source
#endif  // ABCD_SOURCE_DERIVED_FRAME_H_
