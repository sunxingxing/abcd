// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "cli_fixture.h"

namespace address_views {
using std::string;
using Json = nlohmann::json;

enum class FaultOrder { None, PostStore, ArrayStore, ReverseLoads, AliasedReload,
                        RepeatedLoad, RepeatedStore, PairLoad, PairStore,
                        ComputedPairStore, LiveAcrossPairLoad, PairSum };

struct Probe {
  string body;
  std::uint64_t index = 1;
  FaultOrder faults = FaultOrder::None;
  // Width of a scalar field or one member of a pair.
  unsigned field_bits = 0, result_bits = 0;
  string terminator = "ret";
  // The first two transfers share a displacement. Zero reload_bits
  // means the reload has the same width as the preceding store.
  unsigned transfer_offset = 0, reload_bits = 0;
  int pair_writeback = 0;
};
struct Recovered {
  Json row;
  string text;
};

using Cases = std::vector<Probe>;
using Outputs = std::span<const Recovered>;

Cases Fields();
Cases Indices();
void CheckFields(Outputs);
void CheckNested(Outputs);
void CheckView(const Recovered& output, bool big);
void CheckTransfers(std::span<const Probe> cases, Outputs output, bool big);
void CheckIndices(Outputs);
void Compare(std::span<const Probe> cases, Outputs output, const string& compiler,
             const string& state, const string& include_dir, bool big = false);
}  // namespace address_views
