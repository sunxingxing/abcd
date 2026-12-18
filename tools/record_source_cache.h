// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TOOLS_RECORD_SOURCE_CACHE_H_
#define ABCD_TOOLS_RECORD_SOURCE_CACHE_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include <filesystem>
#include <optional>
#include <memory>
#include <string>
#include <string_view>

#include "abcd/abc/metadata_index.h"
#include "abcd/corpus/abc_file.h"

namespace abcd::tools {
enum class SourceLanguage : std::uint8_t { kModule, kScript, kCommonJs, kArkTs };

struct CachedRecordSource {
  SourceLanguage language;
  std::string text;
};

// Stable across shards and worker counts. Each page is a permutation, with
// an odd rotation between pages so strided selections spread across slots.
// For oversubscribed exports only one selected record owns each slot. This
// prevents a sequential scan from evicting every hit before reaching it.
class RecordCacheSlots {
 public:
  static constexpr std::size_t kCount = 4096;
  static constexpr std::size_t Slot(std::size_t index) {
    return (index + index / kCount * 97) % kCount;
  }

  void Consider(std::size_t index, std::span<const abc::RecordInfo> records) {
    if (records.size() <= kCount) return;
    if (owners_.empty()) owners_.resize(kCount, records.size());
    auto& owner = owners_[Slot(index)];
    if (owner == records.size() || records[index].method_count > records[owner].method_count ||
        (records[index].method_count == records[owner].method_count && index < owner))
      owner = index;
  }

  bool Owns(std::size_t index) const {
    return owners_.empty() || owners_[Slot(index)] == index;
  }

 private:
  std::vector<std::size_t> owners_;
};

// Stores verified, complete source for the default source contract. Callers
// still plan output names from the current input and own publication.
class RecordSourceCache {
 public:
  static constexpr std::size_t kMaxSourceBytes = 512 * 1024;
  [[nodiscard]] static std::optional<RecordSourceCache> Open(const corpus::Sha256& input);
  [[nodiscard]] std::optional<CachedRecordSource> Load(std::size_t index, abc::EntityOffset record) const;
  [[nodiscard]] std::string LoadSites(std::uint64_t input_size) const;
  void StoreSites(std::string_view data) const;
  void Store(std::size_t index, abc::EntityOffset record, SourceLanguage language,
             std::string_view prefix, std::string_view text) const;

 private:
  struct Directories;
  RecordSourceCache(std::shared_ptr<Directories> directories, corpus::Sha256 key)
      : directories_(std::move(directories)), key_(key) {}
  [[nodiscard]] std::size_t Slot(std::size_t index) const;
  std::shared_ptr<Directories> directories_;
  corpus::Sha256 key_;
};
}  // namespace abcd::tools

#endif
