// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <iterator>
#include <map>
#include <string_view>

#include "abcd/artifact/dispatch_table.h"

namespace abcd::artifact {

// A display annotation, not a pointer type or a prediction of runtime memory.
// The text borrows the backend's file bytes for the duration of Visit.
struct InitialText {
  LoadCoordinate coordinate;
  std::string_view text;
};

// Owned by one export inside Backend::Visit. Each disjoint run includes
// its stopping byte (NUL, unsupported byte or last available byte).
class InitialTextIndex {
 public:
  explicit InitialTextIndex(const Backend& backend) : backend_(backend) {}

  std::optional<InitialText> Observe(const Address& start, const ReadingInput& input) {
    if (!input.pc_address || input.bits != 64 ||
        input.evaluation != ReadingInput::Evaluation::kImmutable) return {};
    const auto key = LoadCoordinate::LinkedTarget(start, *input.pc_address);
    if (!key) return {};
    const auto bytes = backend_.ReadOnlyData(VirtualAddress{key->address});
    if (bytes.empty() || bytes.size() - 1 > UINT64_MAX - key->address) return {};
    const auto run = Scan(key->address, bytes);
    if (!run.terminated || run.last == key->address || run.last - key->address >= bytes.size()) return {};
    return InitialText{*key, {reinterpret_cast<const char*>(bytes.data()),
                              static_cast<std::size_t>(run.last - key->address)}};
  }

 private:
  struct Run {
    std::uint64_t last;
    bool terminated;
  };

  Run Scan(std::uint64_t start, Bytes bytes) {
    auto next = runs_.upper_bound(start);
    if (next != runs_.begin()) {
      const auto& prior = std::prev(next)->second;
      if (start <= prior.last) return prior;
    }
    // Stop before reexamining an indexed suffix, including rejected
    // suffixes. Never cross the backend's file or relocation boundary.
    const auto end = start + (bytes.size() - 1);
    Run run{end, false};
    for (std::size_t i = 0; i < bytes.size(); ++i) {
      if (next != runs_.end() && start + i == next->first) {
        if (next->second.last <= end) {
          run = next->second;
          next = runs_.erase(next);
        } else {
          run.last = next->first - 1;
        }
        break;
      }
      const auto c = bytes[i];
      if ((c >= 0x20 && c <= 0x7e) || c == '\t' || c == '\r' || c == '\n') continue;
      run = {start + i, c == 0};
      break;
    }
    runs_.emplace_hint(next, start, run);
    return run;
  }

  const Backend& backend_;
  std::map<std::uint64_t, Run> runs_;
};

}  // namespace abcd::artifact
