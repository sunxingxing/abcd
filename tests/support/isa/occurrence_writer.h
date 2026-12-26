// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "event_correspondence.h"

#include <filesystem>
#include <string>

namespace isa_oracle {
// Publish a complete gzip JSONL file at destination. Reports are keyed by
// decimal record ID and contain the corresponding CompareEvents results.
void WriteOccurrences(const std::filesystem::path& destination, const std::string& digest,
                      const Json& rows, const Json& reports);
}  // namespace isa_oracle
