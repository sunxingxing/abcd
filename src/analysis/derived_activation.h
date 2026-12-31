// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_ANALYSIS_DERIVED_ACTIVATION_H_
#define ABCD_ANALYSIS_DERIVED_ACTIVATION_H_

#include <optional>
#include <vector>
#include "abcd/abc/method_body.h"
#include "abcd/abc/frame_layout.h"
#include "abcd/abc/pool_reference.h"

namespace abcd::analysis {
struct ActivationProof {
  struct Decision {
    abc::CodeOffset pc;
    bool taken;
  };
  abc::CodeOffset allocation, call, binding_check, commit;
  // The normal prefix is deterministic. These decisions do NOT apply to
  // any later visit to the same dispatch instructions.
  std::vector<Decision> first_only;
  std::vector<abc::CodeOffset> initialized_checks, returns, throws;
  // Conditional facts only. Before using this result the family owner MUST
  // independently prove the children and descendants never write to the cell.
  // This is not permission to replace a lexical access or emit native super.
  std::vector<abc::CodeOffset> requires_read_only_child;
  bool may_repeat = false;
};
// Validated, unmodified decoded body + matching ABI from an ordinary derived
// constructor. Propagating abrupt completions remain intact. "throws" denotes
// explicit throw operands only. No claims about field/host/closure lowering.
// For N instructions and R referenced registers, the prefix visits each
// instruction at most once with O(log(R+1)) slot lookups. The post-binding
// slice is O(N) besides RegisterSsa::BuildSites and its sparse result. Each
// required SSA value and incoming edge is expanded at most once, with
// indexed read/phi queries. No table is indexed by the declared frame size.
[[nodiscard]] std::optional<ActivationProof> AnalyzeActivations(const abc::MethodBody&, const abc::FrameLayout&,
                                                                abc::ProfileId);
struct ActivationReads {
  std::vector<abc::CodeOffset> local, previous;
  // Resolve in the child pool and exclude direct eval before use.
  std::vector<abc::PoolIndex> global_names;
};
// Validated ordinary child and matching layout, resolved by the family
// owner at the original creation. No scope changes or nested captures.
// The owner must separately verify the first outer slot and TDZ semantics.
[[nodiscard]] std::optional<ActivationReads> ReadOnlyActivationLeaf(const abc::MethodBody&,
                                                                    const abc::FrameLayout&, abc::ProfileId);
}  // namespace abcd::analysis
#endif  // ABCD_ANALYSIS_DERIVED_ACTIVATION_H_
