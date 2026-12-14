// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SRC_ABC_METADATA_CURSOR_H_
#define ABCD_SRC_ABC_METADATA_CURSOR_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>

#include "abcd/abc/metadata_index.h"

namespace abcd::corpus {
class AbcFile;
}

namespace abcd::abc {

inline constexpr std::size_t kMetadataWindowBytes = 4096;

// A synchronous record reader may share one aligned input window across
// cursors. Each cursor still enforces its own limits. Unchanged-file checks
// guard publishing the staged export.
class MetadataReadWindow {
 public:
  explicit MetadataReadWindow(const corpus::AbcFile& file);
  ~MetadataReadWindow();
  MetadataReadWindow(const MetadataReadWindow&) = delete;
  MetadataReadWindow& operator=(const MetadataReadWindow&) = delete;

 private:
  friend class MetadataCursor;
  std::optional<std::size_t> CopyAt(std::uint32_t offset, std::span<std::uint8_t> target);
  inline static thread_local MetadataReadWindow* active_ = nullptr;
  MetadataReadWindow* previous_;
  const corpus::AbcFile& file_;
  std::uint32_t start_ = 0;
  std::size_t size_ = 0;
  std::array<std::uint8_t, kMetadataWindowBytes> bytes_;
};

// Borrow the immutable file image when the cursor's entire range is covered.
// Streaming reads use a bounded window and retain their typed read errors.
class MetadataCursor {
 public:
  MetadataCursor(const corpus::AbcFile& file, std::uint32_t offset,
                 std::uint32_t limit);
  MetadataCursor(const MetadataCursor&) = delete;
  MetadataCursor& operator=(const MetadataCursor&) = delete;
  std::uint32_t Position() const;
  // Reuse the bounded window for another already range-checked entity.
  bool Seek(std::uint32_t offset) {
    if (offset > limit_) return false;
    position_ = offset; buffer_start_ = buffer_end_ = 0;
    return true;
  }
  std::variant<std::uint8_t, MetadataError> U8();
  std::variant<std::uint16_t, MetadataError> U16();
  std::variant<std::uint32_t, MetadataError> U32();
  std::variant<std::uint32_t, MetadataError> Uleb();
  std::variant<std::uint32_t, MetadataError> SlebBits();
  bool Skip(std::uint64_t count);

 private:
  const corpus::AbcFile& file_;
  std::uint32_t position_;
  std::uint32_t limit_;
  const std::uint8_t* snapshot_ = nullptr;
  std::uint32_t buffer_start_ = 0;
  std::uint32_t buffer_end_ = 0;
  std::array<std::uint8_t, kMetadataWindowBytes> buffer_;
};

// Validates the same encoding and returns its byte length without copying.
std::variant<std::size_t, MetadataError> ScanMetadataString(
    MetadataCursor* cursor, std::uint32_t* utf16_length, std::string* output = nullptr);

std::variant<std::string, MetadataError> ReadMetadataString(
    MetadataCursor* cursor, std::uint32_t* utf16_length);

}  // namespace abcd::abc

#endif  // ABCD_SRC_ABC_METADATA_CURSOR_H_
