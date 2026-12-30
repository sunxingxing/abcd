// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/corpus/abc_file.h"
#include "abcd/corpus/content_digest.h"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>

namespace {
using abcd::corpus::AbcFile;
using abcd::corpus::FileError;
using abcd::corpus::FileFingerprint;

void Check(bool condition) {
  if (!condition) {
    std::cerr << "abc_file_test failed\n";
    std::abort();
  }
}

class FixtureFile {
 public:
  FixtureFile() {
    char pattern[] = "abc_file_test.XXXXXX";
    const int fd = mkstemp(pattern);
    Check(fd >= 0);
    Check(close(fd) == 0);
    path_ = pattern;
  }
  ~FixtureFile() { std::filesystem::remove(path_); }
  const std::filesystem::path& path() const { return path_; }
  void Write(const std::string& bytes) {
    std::ofstream stream(path_, std::ios::binary | std::ios::trunc);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    stream.close();
    Check(!stream.fail());
  }

 private:
  std::filesystem::path path_;
};

std::unique_ptr<AbcFile> Open(const FixtureFile& fixture) {
  auto opened = AbcFile::Open(fixture.path());
  Check(std::holds_alternative<std::unique_ptr<AbcFile>>(opened));
  return std::move(std::get<std::unique_ptr<AbcFile>>(opened));
}

void ReadsWithCheckedOffsets() {
  FixtureFile fixture;
  fixture.Write("abc");
  auto file = Open(fixture);
  std::array<std::uint8_t, 2> bytes{};
  Check(!file->ReadAt(1, bytes));
  Check(bytes[0] == 'b' && bytes[1] == 'c');
  Check(file->ReadAt(2, bytes) == FileError::kBounds);
  Check(file->ReadAt(std::numeric_limits<std::uint64_t>::max(), bytes) ==
        FileError::kBounds);
  Check(!file->ReadAt(3, {}));
  Check(file->ReadAt(4, {}) == FileError::kBounds);
  Check(!file->CheckUnchanged());
  // Bounds errors are format errors, not input faults.
  Check(!file->ReadFailed());
  // A short read (here: truncation after open) is a sticky input fault, even
  // after a later read succeeds.
  std::filesystem::resize_file(fixture.path(), 1);
  Check(file->ReadAt(1, bytes) == FileError::kRead);
  Check(file->ReadFailed());
  std::array<std::uint8_t, 1> first{};
  Check(!file->ReadAt(0, first));
  Check(file->ReadFailed());
}

void ReadsBeyondSigned32BitOffset() {
  constexpr auto offset = std::uint64_t{std::numeric_limits<std::int32_t>::max()} + 1;
  FixtureFile fixture;
  fixture.Write("begin");
  // Seek past the signed 32-bit boundary without allocating the gap.
  std::fstream stream(fixture.path(), std::ios::binary | std::ios::in | std::ios::out);
  stream.seekp(static_cast<std::streamoff>(offset));
  stream.put('x');
  stream.close();
  Check(!stream.fail());

  auto file = Open(fixture);
  Check(file->Size() == offset + 1);
  std::array<std::uint8_t, 2> bytes{};
  Check(!file->ReadAt(offset - 1, bytes));
  Check(bytes[0] == 0 && bytes[1] == 'x');
  Check(!file->ReadAt(0, bytes));
  Check(bytes[0] == 'b' && bytes[1] == 'e');
  Check(!file->CheckUnchanged());
}

void HashesKnownEmptyDigest() {
  FixtureFile fixture;
  auto file = Open(fixture);
  auto result = file->Fingerprint();
  Check(std::holds_alternative<FileFingerprint>(result));
  const auto& fingerprint = std::get<FileFingerprint>(result);
  Check(std::get<abcd::corpus::Sha256>(ContentDigest(*file)) == fingerprint.sha256);
  constexpr std::array<std::uint8_t, 32> kEmptySha256 = {
      0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14, 0x9a, 0xfb, 0xf4,
      0xc8, 0x99, 0x6f, 0xb9, 0x24, 0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b,
      0x93, 0x4c, 0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55};
  Check(fingerprint.sha256.bytes == kEmptySha256);
  Check(fingerprint.size == 0 && fingerprint.prefix_size == 0);
  Check(fingerprint.adler32 == 1);
}

void HashesMultipleChunksAndPreservesPrefix() {
  FixtureFile fixture;
  // Independent known vector: SHA-256 of 100000 ASCII 'a' bytes.
  fixture.Write(std::string(100000, 'a'));
  auto file = Open(fixture);
  auto result = file->Fingerprint();
  Check(std::holds_alternative<FileFingerprint>(result));
  const auto& fingerprint = std::get<FileFingerprint>(result);
  Check(std::get<abcd::corpus::Sha256>(ContentDigest(*file)) == fingerprint.sha256);
  constexpr std::array<std::uint8_t, 32> kSha256 = {
      0x6d, 0x1c, 0xf2, 0x2d, 0x7c, 0xc0, 0x9b, 0x08, 0x5d, 0xfc, 0x25,
      0xee, 0x1a, 0x1f, 0x3a, 0xe0, 0x26, 0x58, 0x04, 0xc6, 0x07, 0xbc,
      0x20, 0x74, 0xad, 0x25, 0x3b, 0xcc, 0x82, 0xfd, 0x81, 0xee};
  Check(fingerprint.sha256.bytes == kSha256);
  Check(fingerprint.size == 100000);
  Check(fingerprint.prefix_size == abcd::abc::kMaxHeaderSize);
  for (auto byte : fingerprint.prefix) Check(byte == 'a');
  // Adler32 excludes magic/checksum, exactly the first 12 bytes.
  std::uint32_t a = 1;
  std::uint32_t b = 0;
  constexpr std::uint32_t kAdlerModulus = 65521;
  for (std::size_t i = 12; i < fingerprint.size; ++i) {
    a = (a + 'a') % kAdlerModulus;
    b = (b + a) % kAdlerModulus;
  }
  Check(fingerprint.adler32 == (b << 16 | a));
  Check(!file->PrepareSnapshot());
  const auto cached = std::get<FileFingerprint>(file->Fingerprint());
  Check(std::get<abcd::corpus::Sha256>(ContentDigest(*file)) == cached.sha256);
  Check(cached.sha256.bytes == kSha256 && cached.adler32 == fingerprint.adler32 &&
        cached.prefix_size == fingerprint.prefix_size && cached.prefix == fingerprint.prefix);
  Check(!file->ReadAt(fingerprint.size, {}));
}

void DetectsMutationAndRejectsNonfiles() {
  FixtureFile fixture;
  auto file = Open(fixture);
  fixture.Write("changed");
  Check(file->CheckUnchanged() == FileError::kChanged);
  auto result = file->Fingerprint();
  Check(std::get<FileError>(result) == FileError::kChanged);
  auto directory = AbcFile::Open(".");
  Check(std::get<FileError>(directory) == FileError::kNotRegular);
  auto missing = AbcFile::Open(fixture.path() / "missing");
  Check(std::get<FileError>(missing) == FileError::kOpen);
}

void SnapshotsEntireLargeFileOnce() {
  FixtureFile fixture;
  constexpr std::size_t size = 128 * 1024 * 1024 + 1;
  fixture.Write("a");
  std::filesystem::resize_file(fixture.path(), size - 1);
  std::ofstream(fixture.path(), std::ios::binary | std::ios::app).put('z');
  auto file = Open(fixture);
  Check(!file->PrepareSnapshot());
  const auto image = file->Snapshot();
  Check(file->IsMapped());
  Check(file->View(size - 1, 1).data() == image.data() + size - 1);
  Check(file->View(size - 1, 2).empty());
  Check(file->View(UINT64_MAX, 1).empty());
  Check(image.size() == size && image.front() == 'a' && image.back() == 'z');
  Check(!file->PrepareSnapshot() && file->Snapshot().data() == image.data());
  Check(!file->SelectSnapshotPrefix(0) && !file->SelectSnapshotPrefix(size + 1));
  Check(file->SelectSnapshotPrefix(2));
  Check(file->Size() == 2 && file->Snapshot().size() == 2 && file->View(1, 2).empty());
  std::array<std::uint8_t, 1> byte{};
  Check(file->ReadAt(2, byte) == FileError::kBounds && !file->CheckUnchanged());
  Check(!file->SelectSnapshotPrefix(1) && !file->SelectSnapshotPrefix(3));
  Check(std::get<FileFingerprint>(file->Fingerprint()).size == 2);
}

void SnapshotKeepsBytesAndRejectsChangedBackingFile() {
  FixtureFile fixture;
  fixture.Write("abc");
  auto snapshot = Open(fixture);
  auto streaming = Open(fixture);
  Check(!snapshot->PrepareSnapshot());
  Check(streaming->Snapshot().empty());
  const auto original_hash = std::get<FileFingerprint>(streaming->Fingerprint());
  const auto cached_hash = std::get<FileFingerprint>(snapshot->Fingerprint());
  Check(cached_hash.sha256 == original_hash.sha256 && cached_hash.adler32 == original_hash.adler32);
  // Same-size rewrites can share a timestamp on coarse filesystems.
  const auto original_time = std::filesystem::last_write_time(fixture.path());
  fixture.Write("xyz");
  std::filesystem::last_write_time(fixture.path(), original_time - std::chrono::seconds(2));
  std::array<std::uint8_t, 2> bytes{};
  Check(!snapshot->ReadAt(1, bytes) && bytes[0] == 'b' && bytes[1] == 'c');
  Check(!streaming->ReadAt(1, bytes) && bytes[0] == 'y' && bytes[1] == 'z');
  Check(snapshot->ReadAt(2, bytes) == FileError::kBounds);
  Check(!snapshot->CheckReadConsistency());
  Check(streaming->CheckReadConsistency() == FileError::kChanged);
  Check(snapshot->CheckUnchanged() == FileError::kChanged);
  Check(std::get<FileError>(snapshot->Fingerprint()) == FileError::kChanged);
  Check(std::get<FileError>(ContentDigest(*snapshot)) == FileError::kChanged);
}

void RejectsFifoWithoutBlocking() {
  FixtureFile fixture;
  Check(std::filesystem::remove(fixture.path()));
  constexpr mode_t kOwnerReadWrite = S_IRUSR | S_IWUSR;
  Check(mkfifo(fixture.path().c_str(), kOwnerReadWrite) == 0);
  const pid_t child = fork();
  Check(child >= 0);
  if (child == 0) {
    constexpr unsigned int kHangGuardSeconds = 2;
    alarm(kHangGuardSeconds);
    const auto result = AbcFile::Open(fixture.path());
    const auto* error = std::get_if<FileError>(&result);
    _exit(error && *error == FileError::kNotRegular ? EXIT_SUCCESS
                                                    : EXIT_FAILURE);
  }
  int status = 0;
  pid_t waited;
  do {
    waited = waitpid(child, &status, 0);
  } while (waited < 0 && errno == EINTR);
  Check(std::filesystem::remove(fixture.path()));
  Check(waited == child && WIFEXITED(status) &&
        WEXITSTATUS(status) == EXIT_SUCCESS);
}

void OpensBeneathRootWithoutParentOrSymlinkTraversal() {
  FixtureFile fixture;
  fixture.Write("abc");
  auto opened = AbcFile::OpenBeneath(".", fixture.path());
  Check(std::holds_alternative<std::unique_ptr<AbcFile>>(opened));
  Check(std::get<std::unique_ptr<AbcFile>>(opened)->Size() == 3);
  const std::array invalid{std::filesystem::path{},
                           std::filesystem::path("."),
                           std::filesystem::path(".."),
                           std::filesystem::absolute(fixture.path()),
                           std::filesystem::path(".") / fixture.path(),
                           std::filesystem::path("..") / fixture.path(),
                           fixture.path() / "",
                           std::filesystem::path(std::string("a\0b", 3))};
  const int directory = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  Check(directory >= 0);
  Check(std::holds_alternative<std::unique_ptr<AbcFile>>(AbcFile::OpenAt(directory, fixture.path())));
  for (const auto& path : invalid) {
    Check(std::get<FileError>(AbcFile::OpenBeneath(".", path)) == FileError::kOpen);
    Check(std::get<FileError>(AbcFile::OpenAt(directory, path)) == FileError::kOpen);
  }
  FixtureFile alias;
  Check(std::filesystem::remove(alias.path()));
  std::filesystem::create_symlink(std::filesystem::absolute(fixture.path()),
                                  alias.path());
  Check(std::get<FileError>(AbcFile::OpenAt(directory, alias.path())) == FileError::kOpen);
  Check(close(directory) == 0);
  Check(std::get<FileError>(AbcFile::OpenBeneath(".", alias.path())) ==
        FileError::kOpen);
}
}  // namespace

int main() {
  ReadsWithCheckedOffsets();
  ReadsBeyondSigned32BitOffset();
  HashesKnownEmptyDigest();
  HashesMultipleChunksAndPreservesPrefix();
  DetectsMutationAndRejectsNonfiles();
  SnapshotsEntireLargeFileOnce();
  SnapshotKeepsBytesAndRejectsChangedBackingFile();
  RejectsFifoWithoutBlocking();
  OpensBeneathRootWithoutParentOrSymlinkTraversal();
}
