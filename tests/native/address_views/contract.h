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

enum class FaultOrder { None, PostStore, ArrayStore, ReverseLoads };

struct Probe {
  string body;
  std::uint64_t index = 1;
  FaultOrder faults = FaultOrder::None;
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
void CheckIndices(Outputs);
void Compare(std::span<const Probe> cases, Outputs output, const string& compiler,
             const string& state, const string& include_dir);
}  // namespace address_views
