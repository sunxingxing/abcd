// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/corpus/manifest.h"

#if defined(_WIN32)
#include "windows_file.h"
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <utility>

#include "manifest_json.h"

namespace abcd::corpus {
#if !defined(_WIN32)
namespace {
constexpr int kInvalidFd = -1;

class ScopedFd {
 public:
  explicit ScopedFd(int fd) : fd_(fd) {}
  ~ScopedFd() {
    if (fd_ >= 0) close(fd_);
  }
  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;
  int Get() const { return fd_; }

 private:
  int fd_;
};

class TempManifest {
 public:
  explicit TempManifest(const std::filesystem::path& target) {
    path_ = target.string() + ".tmp.XXXXXX";
    fd_ = mkstemp(path_.data());
  }
  ~TempManifest() {
    if (fd_ >= 0) close(fd_);
    if (fd_ >= 0 && !renamed_) unlink(path_.c_str());
  }
  TempManifest(const TempManifest&) = delete;
  TempManifest& operator=(const TempManifest&) = delete;
  int Get() const { return fd_; }
  bool Rename(const std::filesystem::path& target) {
    if (rename(path_.c_str(), target.c_str()) != 0) return false;
    renamed_ = true;
    return true;
  }

 private:
  std::string path_;
  int fd_ = kInvalidFd;
  bool renamed_ = false;
};
}  // namespace

ManifestStore::ManifestStore(std::filesystem::path path)
    : path_(std::move(path)) {}

ManifestStore::~ManifestStore() {
  if (lock_fd_ >= 0) close(lock_fd_);
}

std::variant<std::unique_ptr<ManifestStore>, ManifestError> ManifestStore::Open(
    const std::filesystem::path& path) {
  auto store = std::unique_ptr<ManifestStore>(new ManifestStore(path));
  const auto lock_path = path.string() + ".lock";
  constexpr mode_t kOwnerReadWrite = S_IRUSR | S_IWUSR;
  store->lock_fd_ = open(lock_path.c_str(),
                         O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK,
                         kOwnerReadWrite);
  if (store->lock_fd_ < 0) return ManifestError::kOpen;
  struct stat stamp {};
  if (fstat(store->lock_fd_, &stamp) != 0 || !S_ISREG(stamp.st_mode)) {
    return ManifestError::kOpen;
  }
  if (flock(store->lock_fd_, LOCK_EX | LOCK_NB) != 0) {
    return errno == EWOULDBLOCK ? ManifestError::kLockBusy
                                : ManifestError::kOpen;
  }
  return store;
}

ManifestResult ManifestStore::Load() const {
  ScopedFd file(
      open(path_.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  if (file.Get() < 0) {
    if (errno == ENOENT) return std::vector<CorpusEntry>{};
    return ManifestError::kRead;
  }
  struct stat stamp {};
  if (fstat(file.Get(), &stamp) != 0 || !S_ISREG(stamp.st_mode) ||
      stamp.st_size < 0) {
    return ManifestError::kRead;
  }
  if (static_cast<std::uint64_t>(stamp.st_size) > kMaxManifestBytes) {
    return ManifestError::kTooLarge;
  }
  std::string bytes(static_cast<std::size_t>(stamp.st_size), '\0');
  std::size_t position = 0;
  while (position < bytes.size()) {
    const auto count =
        read(file.Get(), bytes.data() + position, bytes.size() - position);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return ManifestError::kRead;
    position += static_cast<std::size_t>(count);
  }
  return DecodeManifest(bytes);
}

std::optional<ManifestError> ManifestStore::Save(
    const std::vector<CorpusEntry>& entries) const {
  auto encoded = EncodeManifest(entries);
  if (const auto* error = std::get_if<ManifestError>(&encoded)) return *error;
  const auto& bytes = std::get<std::string>(encoded);
  const auto parent = path_.has_parent_path() ? path_.parent_path()
                                              : std::filesystem::path(".");
  ScopedFd directory(open(parent.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY));
  if (directory.Get() < 0) return ManifestError::kWrite;
  TempManifest temporary(path_);
  if (temporary.Get() < 0) return ManifestError::kWrite;
  std::size_t position = 0;
  while (position < bytes.size()) {
    const auto count = write(temporary.Get(), bytes.data() + position,
                             bytes.size() - position);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return ManifestError::kWrite;
    position += static_cast<std::size_t>(count);
  }
  if (fsync(temporary.Get()) != 0) return ManifestError::kWrite;
  if (!temporary.Rename(path_)) return ManifestError::kRename;
  // Rename committed a complete file. Sync failure cannot promise rollback.
  if (fsync(directory.Get()) != 0) return ManifestError::kCommittedNotDurable;
  return std::nullopt;
}
#else
ManifestStore::ManifestStore(std::filesystem::path path) : path_(std::move(path)) {}

ManifestStore::~ManifestStore() {
  if (lock_) CloseHandle(lock_);
}

std::variant<std::unique_ptr<ManifestStore>, ManifestError> ManifestStore::Open(
    const std::filesystem::path& path) {
  auto store = std::unique_ptr<ManifestStore>(new ManifestStore(path));
  auto lock_path = path;
  lock_path += L".lock";
  detail::WindowsHandle lock(CreateFileW(lock_path.c_str(), GENERIC_READ | GENERIC_WRITE,
      0, nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!lock) return GetLastError() == ERROR_SHARING_VIOLATION ?
      ManifestError::kLockBusy : ManifestError::kOpen;
  if (!detail::WindowsPlainFile(lock.Get())) return ManifestError::kOpen;
  store->lock_ = lock.Release();
  return store;
}

ManifestResult ManifestStore::Load() const {
  detail::WindowsHandle file(CreateFileW(path_.c_str(), GENERIC_READ,
      FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!file) {
    if (GetLastError() == ERROR_FILE_NOT_FOUND) return std::vector<CorpusEntry>{};
    return ManifestError::kRead;
  }
  LARGE_INTEGER size{};
  if (!detail::WindowsPlainFile(file.Get()) || !GetFileSizeEx(file.Get(), &size) || size.QuadPart < 0)
    return ManifestError::kRead;
  if (static_cast<std::uint64_t>(size.QuadPart) > kMaxManifestBytes) return ManifestError::kTooLarge;
  std::string bytes(static_cast<std::size_t>(size.QuadPart), '\0');
  for (std::size_t position = 0; position < bytes.size();) {
    const auto length = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - position, MAXDWORD));
    DWORD count = 0;
    if (!ReadFile(file.Get(), bytes.data() + position, length, &count, nullptr) || count == 0)
      return ManifestError::kRead;
    position += count;
  }
  return DecodeManifest(bytes);
}

std::optional<ManifestError> ManifestStore::Save(const std::vector<CorpusEntry>& entries) const {
  auto encoded = EncodeManifest(entries);
  if (const auto* error = std::get_if<ManifestError>(&encoded)) return *error;
  const auto& bytes = std::get<std::string>(encoded);
  const auto temporary = detail::WindowsTemporarySibling(path_);
  bool flushed = false;
  {
    detail::WindowsHandle file(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return ManifestError::kWrite;
    std::size_t position = 0;
    while (position < bytes.size()) {
      const auto length = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - position, MAXDWORD));
      DWORD count = 0;
      if (!WriteFile(file.Get(), bytes.data() + position, length, &count, nullptr) || count == 0) break;
      position += count;
    }
    flushed = position == bytes.size() && FlushFileBuffers(file.Get());
  }
  // The staged file is on the same volume and becomes visible in one rename.
  if (flushed && MoveFileExW(temporary.c_str(), path_.c_str(),
      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return std::nullopt;
  DeleteFileW(temporary.c_str());
  return flushed ? ManifestError::kRename : ManifestError::kWrite;
}
#endif
}  // namespace abcd::corpus
