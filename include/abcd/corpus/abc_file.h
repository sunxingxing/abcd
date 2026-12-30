// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_CORPUS_ABC_FILE_H_
#define ABCD_CORPUS_ABC_FILE_H_

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <variant>

#include "abcd/abc/header.h"

namespace abcd::abc {
class ConstantPoolCache;
class MethodBodyCache;
}

namespace abcd::corpus {

enum class FileError {
  kOpen,
  kStat,
  kNotRegular,
  kRead,
  kBounds,
  kChanged,
  kHash
};

struct Sha256 {
  std::array<std::uint8_t, 32> bytes{};
  auto operator<=>(const Sha256&) const = default;
};

struct FileFingerprint {
  Sha256 sha256;
  std::uint64_t size = 0;
  std::uint32_t adler32 = 1;
  std::array<std::uint8_t, abc::kMaxHeaderSize> prefix{};
  std::size_t prefix_size = 0;
};

// Owns one read-only descriptor. Readers use positional IO, never a shared
// cursor. Invariant: hash and classification use this same open file, not a
// reopened path.
class AbcFile {
 public:
  static std::variant<std::unique_ptr<AbcFile>, FileError> Open(
      const std::filesystem::path& path);
#if !defined(_WIN32)
  // Open a single regular file relative to a borrowed, pinned directory.
  static std::variant<std::unique_ptr<AbcFile>, FileError> OpenAt(
      int directory, const std::filesystem::path& name);
#endif
  // Pin each directory while traversing an untrusted relative corpus path;
  // reject symlinks and parent components rather than checking then reopening.
  static std::variant<std::unique_ptr<AbcFile>, FileError> OpenBeneath(
      const std::filesystem::path& root, const std::filesystem::path& relative);
  ~AbcFile();
  AbcFile(const AbcFile&) = delete;
  AbcFile& operator=(const AbcFile&) = delete;

  std::uint64_t Size() const;
  // Populate before sharing the file with workers. Share one immutable image
  // of the entire input, falling back to positional reads if allocation fails.
  [[nodiscard]] std::optional<FileError> PrepareSnapshot();
  // Before any decoder or cache use, confine all readers to an immutable
  // prefix. The descriptor stamp and backing allocation remain whole.
  [[nodiscard]] bool SelectSnapshotPrefix(std::size_t bytes);
  // Borrows immutable bytes until this file is destroyed. Empty for streaming input.
  std::span<const std::uint8_t> Snapshot() const;
  // A non-owning slice. Empty if positional I/O is needed or the range is invalid.
  [[nodiscard]] std::span<const std::uint8_t> View(std::uint64_t offset, std::size_t length) const;
  [[nodiscard]] bool IsMapped() const;
  abc::ConstantPoolCache& Constants() const { return *constants_; }
  abc::MethodBodyCache& Bodies() const { return *bodies_; }
  std::optional<FileError> ReadAt(std::uint64_t offset,
                                  std::span<std::uint8_t> bytes) const;
  // Decoders and content-keyed cache stores only need stable bytes.
  // A published snapshot is immutable.
  // Streaming readers still check the descriptor at every existing boundary.
  std::optional<FileError> CheckReadConsistency() const {
    if (snapshot_) return std::nullopt;
    return CheckUnchanged();
  }
  // Always inspect the backing descriptor, including for snapshot readers.
  // Fingerprinting and final export publication use this stronger check.
  std::optional<FileError> CheckUnchanged() const;
  // Sticky: true once any positional read failed or hit early end of file.
  // Stages may fold a read error into their own typed failure; callers that
  // isolate failures consult this out-of-band signal instead.
  bool ReadFailed() const { return read_failed_.load(std::memory_order_relaxed); }
  std::variant<FileFingerprint, FileError> Fingerprint() const;

 private:
#if !defined(_WIN32)
  static std::variant<std::unique_ptr<AbcFile>, FileError> OpenPath(
      int directory, const std::filesystem::path& path);
#endif
  std::optional<FileError> ValidateRegular();
  AbcFile();
#if defined(_WIN32)
  struct Stamp {
    std::uint64_t size;
    std::int64_t write_time;
    std::int64_t change_time;
    bool operator==(const Stamp&) const = default;
  };
  std::optional<FileError> ReadStamp(Stamp&) const;
  void* handle_ = nullptr;
  Stamp stamp_{};
#else
  int fd_ = -1;
  struct stat stamp_{};
#endif
  mutable std::atomic<bool> read_failed_{false};
  struct Storage;
  std::unique_ptr<Storage> snapshot_;
  std::unique_ptr<abc::ConstantPoolCache> constants_;
  std::unique_ptr<abc::MethodBodyCache> bodies_;
};

}  // namespace abcd::corpus
#endif  // ABCD_CORPUS_ABC_FILE_H_
