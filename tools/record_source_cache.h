// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TOOLS_RECORD_SOURCE_CACHE_H_
#define ABCD_TOOLS_RECORD_SOURCE_CACHE_H_

#include <cstdint>
#include <filesystem>
#include <optional>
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

// Stores verified, complete source for the default source contract. Callers
// still plan output names from the current input and own publication.
class RecordSourceCache {
 public:
  static constexpr std::size_t kMaxSourceBytes = 512 * 1024;
  [[nodiscard]] static std::optional<RecordSourceCache> Open(const corpus::Sha256& input);
  [[nodiscard]] std::optional<CachedRecordSource> Load(abc::EntityOffset record) const;
  void Store(abc::EntityOffset record, SourceLanguage language, std::string_view text) const;

 private:
  RecordSourceCache(std::filesystem::path root, corpus::Sha256 key)
      : root_(std::move(root)), key_(key) {}
  [[nodiscard]] std::filesystem::path Slot(abc::EntityOffset record) const;
  std::filesystem::path root_;
  corpus::Sha256 key_;
};
}  // namespace abcd::tools

#endif
