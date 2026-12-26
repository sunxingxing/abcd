// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "isa/event_correspondence.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace isa_oracle {
// These paths come from the test registry and the current build, independently
// of the evidence. The same writer may be registered for multiple producers.
struct TrustedProducer {
  std::filesystem::path source;
  std::filesystem::path writer;
};

using OccurrenceKey = std::tuple<std::string, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t>;
OccurrenceKey Key(const Json& row);

struct EvidenceInput {
  std::filesystem::path abc;
  std::string digest;
};

// A persistent consumer must commit its transaction only after Read returns.
// The caller owns storage and can keep the existing on-disk occurrence index.
class EvidenceReader {
 public:
  EvidenceReader(std::string engine_digest, std::string probe_digest,
                 const std::vector<TrustedProducer>& producers);
  using Consumer = std::function<void(const OccurrenceKey& key, const Json& passes)>;
  EvidenceInput Read(const std::filesystem::path& file, const Consumer& consume) const;
  static Json Lookup(const Json& instruction, const Json& passes);

 private:
  std::string engine_digest_, probe_digest_;
  std::map<std::filesystem::path, std::pair<std::string, Json>> trusted_;
};

// Hold one ABC at a time. Duplicate submissions may supply complementary
// witnesses, but every indexed site must match the fresh probe exactly once.
class OccurrenceIndex {
 public:
  void Import(const EvidenceReader& reader, const std::filesystem::path& file);
  Json Lookup(const Json& instruction) const;
  Json Join(const Json& instruction);
  void RequireComplete() const;
  const EvidenceInput& Input() const { return input_; }
  std::size_t Imported() const { return imported_; }
  std::size_t Size() const { return entries_.size(); }

 private:
  struct Entry {
    Json passes;
    bool matched = false;
  };
  EvidenceInput input_;
  std::map<OccurrenceKey, Entry> entries_;
  std::size_t imported_ = 0;
  std::size_t matched_ = 0;
  bool joining_ = false;
};

// Retained event bytes for the independent round-trip comparison.
class EventBudget {
 public:
  explicit EventBudget(std::size_t capacity) : remaining_(capacity) {}
  void Admit(std::size_t charge);
  std::size_t Remaining() const { return remaining_; }

 private:
  std::size_t remaining_;
};
}  // namespace isa_oracle
