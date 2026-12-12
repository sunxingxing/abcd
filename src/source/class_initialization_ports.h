// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_INITIALIZATION_PORTS_H_
#define ABCD_SOURCE_CLASS_INITIALIZATION_PORTS_H_
#include "original_flow.h"
namespace abcd::source {
struct RecoveryFlow;
struct FlowOriginalAction;
class FlowDominanceCache;
// A later, private cache write materializes the already initialized class;
// it cannot stand in for the raw inner Commit.
void VerifyClassInitializationCache(const RecoveryFlow&,
                                    const OriginalClassInitializationPort&,
                                    const FlowOriginalAction&);
// Fresh original graph is required when retaining ports. Subsequent proposals
// recheck those immutable roles against native class events and physical
// writes.
void RetainClassInitializationPorts(const analysis::ValueProgram&,
                                    const FunctionTree&, OriginalFlow&);
void VerifyClassInitializationRecovery(const FunctionTree&, const RecoveryFlow&,
                                       FlowDominanceCache* = nullptr);
}  // namespace abcd::source
#endif
