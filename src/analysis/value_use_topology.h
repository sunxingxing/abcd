#ifndef ABCD_ANALYSIS_VALUE_USE_TOPOLOGY_H_
#define ABCD_ANALYSIS_VALUE_USE_TOPOLOGY_H_

#include "abcd/analysis/value_ir.h"

namespace abcd::analysis {
struct ValueUseTopology {
  std::size_t live_phi_inputs = 0;
};

std::variant<ValueUseTopology, ValueGraphError> VerifyValueUseTopology(
    const ValueProgram& program, std::size_t scratch_bytes);
}  // namespace abcd::analysis

#endif
