// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <bit>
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
  bool ascii;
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
    // A continuation cannot start text or split an existing cached scalar.
    if (bytes.empty() || Continuation(bytes.front()) ||
        bytes.size() - 1 > UINT64_MAX - key->address) return {};
    const auto run = Scan(key->address, bytes);
    if (!run.terminated || run.last == key->address || run.last - key->address >= bytes.size()) return {};
    return InitialText{*key, {reinterpret_cast<const char*>(bytes.data()),
                              static_cast<std::size_t>(run.last - key->address)},
                       key->address >= run.last_continuation};
  }

 private:
  struct Run {
    std::uint64_t last;
    bool terminated;
    // Final continuation byte, or zero for ASCII. Queries never start on one.
    std::uint64_t last_continuation = 0;
  };

  static bool Continuation(std::uint8_t byte) { return (byte & 0xc0) == 0x80; }

  // Standard UTF-8 only. Exclude line separators and bidirectional
  // controls that would change the presentation of a source comment.
  static unsigned MultibyteWidth(Bytes bytes) {
    const auto lead = bytes.front();
    if (lead < 0xc2 || lead > 0xf4) return 0;
    const unsigned width = std::countl_one(lead);
    if (width > bytes.size()) return 0;
    std::uint32_t scalar = lead & (0x7f >> width);
    for (unsigned i = 1; i < width; ++i) {
      if (!Continuation(bytes[i])) return 0;
      scalar = (scalar << 6) | (bytes[i] & 0x3f);
    }
    if ((width == 3 && scalar < 0x800) || (width == 4 && scalar < 0x10000) ||
        (scalar >= 0xd800 && scalar <= 0xdfff) || scalar > 0x10ffff ||
        scalar < 0xa0 || scalar == 0x61c || scalar == 0x200e || scalar == 0x200f ||
        (scalar >= 0x2028 && scalar <= 0x202e) || (scalar >= 0x2066 && scalar <= 0x2069))
      return 0;
    return width;
  }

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
          const auto& suffix = next->second;
          run.last = suffix.last;
          run.terminated = suffix.terminated;
          if (suffix.last_continuation) run.last_continuation = suffix.last_continuation;
          next = runs_.erase(next);
        } else {
          run.last = next->first - 1;
        }
        break;
      }
      const auto c = bytes[i];
      if ((c >= 0x20 && c <= 0x7e) || c == '\t' || c == '\r' || c == '\n') continue;
      if (const auto width = MultibyteWidth(bytes.subspan(i))) {
        i += width - 1;
        run.last_continuation = start + i;
        continue;
      }
      run.last = start + i;
      run.terminated = c == 0;
      break;
    }
    runs_.emplace_hint(next, start, run);
    return run;
  }

  const Backend& backend_;
  std::map<std::uint64_t, Run> runs_;
};

}  // namespace abcd::artifact
