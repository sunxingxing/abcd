// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_OBJECT_INSTALLATION_FLOW_H_
#define ABCD_SOURCE_OBJECT_INSTALLATION_FLOW_H_
#include "recovery_flow.h"
namespace abcd::source {
// Resolve every retained property to its current native action. A missing or
// rewritten member withdraws the whole group's exception-context agreement.
// This does not merge actions or establish a raw Before/Commit correspondence.
void ResolveObjectInstallationActions(const FunctionTree&, RecoveryFlow&);
// Structural candidate ports for the original installation. Source publication
// must additionally pass VerifyObjectInstallationActions after common effect
// refinement; initial conservative throw edges are not completion evidence.
void ProjectObjectInstallationActions(const FunctionTree&, RecoveryFlow&);
void VerifyObjectInstallationActions(const FunctionTree&, const RecoveryFlow&);
}  // namespace abcd::source
#endif
