// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CALLER_EXIT_H_
#define ABCD_SOURCE_CALLER_EXIT_H_
#include <optional>
#include <vector>
#include "exception_forwarding.h"

namespace abcd::source {
struct CallerReceiverReturn {
  ForwardedReceiverReturn sites;
  analysis::DispatchTarget dispatch;
};
// Whether an operation of a phased graph throws only to the caller, or to a
// local handler whose entry just rethrows its catch value unchanged (an
// environment cleanup `poplexenv; throw`), which is equivalent. Normal graphs
// have no local handlers. Forwarding summaries and catch values are computed
// once, on the first operation with a local handler; each query is
// O(log exits). Budget failures throw ForInFailure (resource or work limit).
class CallerExits {
 public:
  explicit CallerExits(const analysis::ValueProgram& graph,
      ForwardingReturns returns = ForwardingReturns::kIgnore) : graph_(graph), returns_(returns) {}
  bool operator()(analysis::OpId op, analysis::SemanticBudget& budget);
  // The exact original handler, without following a forwarding path.
  const analysis::ValueHandler* LocalHandler(analysis::OpId, analysis::SemanticBudget&) const;
  // All live local arrivals must forward to the caller, using the same
  // environment and catch-payload prerequisites as the per-operation query.
  bool AllLocalHandlersForward(analysis::SemanticBudget& budget);
  // A crossing lexical cleanup can be omitted if its live entries forward
  // to the caller and doing so cannot expose a still-active handler.
  std::vector<analysis::TryId> CallerCleanupRegions(const abc::MethodBody&,
                                                   analysis::SemanticBudget&);
  // The constructor's return check leaves the invocation when its original
  // handler only rethrows the pending payload and its success only returns
  // that receiver. The callable owner must still certify receiver identity.
  std::vector<CallerReceiverReturn> CallerReceiverReturns(analysis::SemanticBudget&);
 private:
  bool ForHandler(const analysis::ValueHandler&, analysis::SemanticBudget&);
  const analysis::ValueProgram& graph_;
  ForwardingReturns returns_;
  std::optional<ExceptionForwarding> forwarding_;
  std::vector<std::optional<analysis::ValueId>> catches_;
};
}  // namespace abcd::source
#endif
