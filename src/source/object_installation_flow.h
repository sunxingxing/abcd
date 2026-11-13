#ifndef ABCD_SOURCE_OBJECT_INSTALLATION_FLOW_H_
#define ABCD_SOURCE_OBJECT_INSTALLATION_FLOW_H_
#include "recovery_flow.h"
namespace abcd::source {
// Resolve every retained property to its current native action. A missing or
// rewritten member withdraws the whole group's exception-context agreement.
// This does not merge actions or establish a raw Before/Commit correspondence.
void ResolveObjectInstallationActions(const FunctionTree&, RecoveryFlow&,
                                      TreeCheckBudget&);
}  // namespace abcd::source
#endif
