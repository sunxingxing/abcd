// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_DETAIL_REGISTER_IDENTITIES_H_
#define ABCD_ANALYSIS_DETAIL_REGISTER_IDENTITIES_H_

#include <algorithm>
#include <limits>
#include <stdexcept>

#include "abcd/analysis/exception_ssa.h"

namespace abcd::analysis::detail {
struct RegisterIdentities {
  std::vector<std::uint32_t> heads, next, targets;
  std::vector<std::optional<SsaValueId>> roots;
};

inline bool IsEntryRegister(const RegisterValue& value, abc::RegisterId expected) {
  const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
  return reg && *reg == expected && std::holds_alternative<MethodEntry>(value.origin);
}

// Directed copy and Phi equations over a verified SSA. Every first root or
// transition to mixed is propagated once. Mixed results cannot equate their
// inputs. A root is a static SSA identity, independent of dynamic repetition.
template<class Ssa, class Quota, class Copies>
RegisterIdentities IndexRegisterIdentities(const Ssa& values, Quota& quota, Copies copies) {
  const auto count = values.Values().size();
  const auto inputs = values.AllInputs();
  if (count >= UINT32_MAX || count > std::numeric_limits<std::size_t>::max() / 2 ||
      inputs.size() >= UINT32_MAX ||
      values.AllReads().size() >= UINT32_MAX - inputs.size()) throw std::length_error("SSA identities");
  RegisterIdentities index;
  auto& [heads, next, targets, roots] = index;
  std::vector<std::uint32_t> pending;
  enum class Identity : std::uint8_t { kUnknown, kValue, kMixed };
  std::vector<std::uint8_t> derived;
  std::vector<Identity> kind;
  quota.Size(heads, count);
  std::fill(heads.begin(), heads.end(), UINT32_MAX);
  quota.Size(derived, count);
  quota.Size(kind, count);
  quota.Size(roots, count);
  const auto capacity = inputs.size() + values.AllReads().size();
  quota.Reserve(next, capacity);
  quota.Reserve(targets, capacity);
  quota.Reserve(pending, 2 * count);
  const auto edge = [&](SsaValueId source, SsaValueId target) {
    quota.Step();
    if (next.size() >= capacity) throw std::length_error("SSA identity edges");
    next.push_back(heads[source.value]);
    targets.push_back(target.value);
    heads[source.value] = static_cast<std::uint32_t>(next.size() - 1);
    derived[target.value] = 1;
  };
  for (const auto& input : inputs) edge(input.value, input.phi);
  copies(edge);
  for (std::uint32_t v = 0; v < count; ++v) {
    quota.Step();
    if (derived[v] || std::holds_alternative<PhiValue>(values.Values()[v].origin)) continue;
    kind[v] = Identity::kValue;
    roots[v] = SsaValueId{v};
    pending.push_back(v);
  }
  for (std::size_t at = 0; at < pending.size(); ++at) {
    const auto value = pending[at];
    for (auto e = heads[value]; e != UINT32_MAX; e = next[e]) {
      quota.Step();
      const auto target = targets[e];
      if (kind[target] == Identity::kMixed) continue;
      if (kind[target] == Identity::kUnknown) {
        kind[target] = kind[value];
        roots[target] = roots[value];
        pending.push_back(target);
      } else if (kind[value] == Identity::kMixed || roots[target] != roots[value]) {
        kind[target] = Identity::kMixed;
        pending.push_back(target);
      }
    }
  }
  quota.Step(count);
  for (std::uint32_t v = 0; v < count; ++v)
    if (kind[v] != Identity::kValue) roots[v].reset();
  return index;
}
}  // namespace abcd::analysis::detail
#endif
