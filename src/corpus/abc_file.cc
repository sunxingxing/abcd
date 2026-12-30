// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/corpus/abc_file.h"
#include "abcd/corpus/content_digest.h"
#include "../abc/constant_pool_cache.h"
#include "../abc/method_body_cache.h"

#include <openssl/evp.h>
#include <zlib.h>
#if defined(_WIN32)
#include "windows_file.h"
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#if defined(__linux__)
#include <sys/sendfile.h>
#endif
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <iterator>
#include <memory>
#include <new>
#include <utility>
#include <string>
#if defined(_WIN32)
#include <vector>
#endif

namespace abcd::corpus {
namespace {
// Fixed streaming capacity, independent of file size and worker count.
constexpr std::size_t kStreamBytes = 64 * 1024;
// Source: pinned runtime_core libpandafile/file.cpp, ValidateChecksum.
constexpr std::uint64_t kChecksumStart = 12;
constexpr std::uint32_t kAdlerSeed = 1;

#if !defined(_WIN32)
bool SameTime(const timespec& left, const timespec& right) {
  return left.tv_sec == right.tv_sec && left.tv_nsec == right.tv_nsec;
}

// Darwin names the same nanosecond-resolution stat fields differently.
// Keep both timestamps: size alone cannot detect same-length input mutation.
bool SameFileTimes(const struct stat& left, const struct stat& right) {
#if defined(__APPLE__)
  return SameTime(left.st_mtimespec, right.st_mtimespec) &&
         SameTime(left.st_ctimespec, right.st_ctimespec);
#else
  return SameTime(left.st_mtim, right.st_mtim) &&
         SameTime(left.st_ctim, right.st_ctim);
#endif
}
#endif
}  // namespace

// The published view never points at a mutable POSIX file: MAP_PRIVATE
// alone cannot protect readers from truncation (SIGBUS).
struct AbcFile::Storage {
  std::size_t extent = 0;
  std::unique_ptr<std::uint8_t[]> heap;
  std::span<const std::uint8_t> bytes;
#if defined(_WIN32)
  HANDLE pinned = INVALID_HANDLE_VALUE;
#endif
  ~Storage() {
#if defined(_WIN32)
    if (pinned != INVALID_HANDLE_VALUE) {
      UnmapViewOfFile(bytes.data());
      CloseHandle(pinned);
    }
#else
    if (!heap && !bytes.empty()) munmap(const_cast<std::uint8_t*>(bytes.data()), bytes.size());
#endif
  }
};

AbcFile::AbcFile() : constants_(std::make_unique<abc::ConstantPoolCache>()),
    bodies_(std::make_unique<abc::MethodBodyCache>()) {}

#if !defined(_WIN32)
AbcFile::~AbcFile() {
  if (fd_ >= 0) close(fd_);
}

std::variant<std::unique_ptr<AbcFile>, FileError> AbcFile::Open(
    const std::filesystem::path& path) {
  return OpenPath(AT_FDCWD, path);
}

std::variant<std::unique_ptr<AbcFile>, FileError> AbcFile::OpenAt(
    int directory, const std::filesystem::path& path) {
  if (directory < 0 || path.has_parent_path() || path.empty() ||
      path == "." || path == ".." || path.native().find('\0') != std::string::npos) return FileError::kOpen;
  return OpenPath(directory, path);
}

std::variant<std::unique_ptr<AbcFile>, FileError> AbcFile::OpenPath(
    int directory, const std::filesystem::path& path) {
  // Allocate ownership before opening: allocation failure must not leak a fd.
  auto file = std::unique_ptr<AbcFile>(new AbcFile);
  // Reject special files after fstat without hanging on a FIFO before that
  // check.
  file->fd_ =
      openat(directory, path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (file->fd_ < 0) return FileError::kOpen;
  if (const auto error = file->ValidateRegular()) return *error;
  return file;
}

std::variant<std::unique_ptr<AbcFile>, FileError> AbcFile::OpenBeneath(
    const std::filesystem::path& root, const std::filesystem::path& relative) {
  if (relative.empty() || relative.has_root_path() ||
      !relative.has_filename() ||
      relative.native().find('\0') != std::string::npos ||
      root.native().find('\0') != std::string::npos)
    return FileError::kOpen;
  for (const auto& part : relative) {
    if (part.empty() || part == "." || part == "..") return FileError::kOpen;
  }
  auto file = std::unique_ptr<AbcFile>(new AbcFile);
  constexpr int kReadFlags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
  file->fd_ = open(root.c_str(), kReadFlags | O_DIRECTORY);
  if (file->fd_ < 0) return FileError::kOpen;
  // openat plus O_NOFOLLOW applies to every component, not just the last one.
  // An opened directory fd remains the anchor if its pathname is replaced.
  for (auto part = relative.begin(); part != relative.end(); ++part) {
    const bool last = std::next(part) == relative.end();
    const int next =
        openat(file->fd_, part->c_str(), kReadFlags | (last ? 0 : O_DIRECTORY));
    if (next < 0) return FileError::kOpen;
    close(file->fd_);
    file->fd_ = next;
  }
  if (const auto error = file->ValidateRegular()) return *error;
  return file;
}

std::optional<FileError> AbcFile::ValidateRegular() {
  if (fstat(fd_, &stamp_) != 0) return FileError::kStat;
  if (!S_ISREG(stamp_.st_mode) || stamp_.st_size < 0)
    return FileError::kNotRegular;
  return std::nullopt;
}

std::uint64_t AbcFile::Size() const {
  if (snapshot_) return snapshot_->extent;
  return static_cast<std::uint64_t>(stamp_.st_size);
}
#else
AbcFile::~AbcFile() {
  if (handle_) CloseHandle(handle_);
}

std::variant<std::unique_ptr<AbcFile>, FileError> AbcFile::Open(const std::filesystem::path& path) {
  if (path.native().find(L'\0') != std::wstring::npos) return FileError::kOpen;
  auto file = std::unique_ptr<AbcFile>(new AbcFile);
  detail::WindowsHandle handle(CreateFileW(path.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
      FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OVERLAPPED, nullptr));
  if (!handle) return FileError::kOpen;
  file->handle_ = handle.Release();
  if (const auto error = file->ValidateRegular()) return *error;
  return file;
}

std::variant<std::unique_ptr<AbcFile>, FileError> AbcFile::OpenBeneath(
    const std::filesystem::path& root, const std::filesystem::path& relative) {
  if (relative.empty() || relative.has_root_path() || !relative.has_filename() ||
      relative.native().find(L'\0') != std::wstring::npos ||
      root.native().find(L'\0') != std::wstring::npos) return FileError::kOpen;
  for (const auto& part : relative) {
    const auto& name = part.native();
    // Win32 normalizes a trailing dot or space and interprets a colon as
    // an alternate stream. Reject those aliases before traversing.
    if (name.empty() || name.back() == L'.' || name.back() == L' ' ||
        name.find(L':') != std::wstring::npos) return FileError::kOpen;
  }
  std::error_code error;
  auto pinned_path = std::filesystem::absolute(root, error);
  if (error) return FileError::kOpen;
  std::vector<detail::WindowsHandle> pinned;
  const auto pin = [&] {
    // Deny deletion/rename and reparse changes until the final file is open.
    detail::WindowsHandle directory(CreateFileW(pinned_path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!directory || !detail::WindowsPlainFile(directory.Get(), true)) return false;
    pinned.push_back(std::move(directory));
    return true;
  };
  if (!pin()) return FileError::kOpen;
  for (auto part = relative.begin(); part != relative.end(); ++part) {
    pinned_path /= *part;
    if (std::next(part) != relative.end() && !pin()) return FileError::kOpen;
  }
  return Open(pinned_path);
}

std::optional<FileError> AbcFile::ReadStamp(Stamp& stamp) const {
  FILE_BASIC_INFO times{};
  FILE_STANDARD_INFO size{};
  if (!GetFileInformationByHandleEx(handle_, FileBasicInfo, &times, sizeof(times)) ||
      !GetFileInformationByHandleEx(handle_, FileStandardInfo, &size, sizeof(size)))
    return FileError::kStat;
  if (size.EndOfFile.QuadPart < 0) return FileError::kNotRegular;
  stamp = {static_cast<std::uint64_t>(size.EndOfFile.QuadPart),
      times.LastWriteTime.QuadPart, times.ChangeTime.QuadPart};
  return std::nullopt;
}

std::optional<FileError> AbcFile::ValidateRegular() {
  if (!detail::WindowsPlainFile(handle_)) return FileError::kNotRegular;
  return ReadStamp(stamp_);
}

std::uint64_t AbcFile::Size() const {
  if (snapshot_) return snapshot_->extent;
  return stamp_.size;
}
#endif

std::optional<FileError> AbcFile::PrepareSnapshot() {
  if (snapshot_ || !Size() || !std::in_range<std::size_t>(Size())) return std::nullopt;
  if (const auto error = CheckUnchanged()) return error;
  const auto size = static_cast<std::size_t>(Size());
  std::unique_ptr<Storage> image(new (std::nothrow) Storage);
  if (!image) return std::nullopt;
#if defined(_WIN32)
  // Deny concurrent writes for the lifetime of this mapping. Reopen by
  // handle so a replacement at the original path cannot redirect reads.
  HANDLE pinned = ReOpenFile(handle_, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, 0);
  if (pinned != INVALID_HANDLE_VALUE) {
    HANDLE section = CreateFileMappingW(pinned, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (section) {
      const auto* view = static_cast<const std::uint8_t*>(
          MapViewOfFile(section, FILE_MAP_READ, 0, 0, size));
      CloseHandle(section);
      if (view) {
        image->pinned = pinned;
        image->bytes = {view, size};
      }
    }
    if (image->bytes.empty()) CloseHandle(pinned);
  }
#else
#if defined(__linux__) && defined(MFD_CLOEXEC)
  // Kernel copy to private backing, without an intermediate userspace buffer.
  const int backing = memfd_create("abcd-input", MFD_CLOEXEC);
  if (backing >= 0) {
    off_t offset = 0;
    while (static_cast<std::size_t>(offset) < size) {
      const auto n = sendfile(backing, fd_, &offset, size - static_cast<std::size_t>(offset));
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) break;
    }
    if (static_cast<std::size_t>(offset) == size) {
      auto* view = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, backing, 0);
      if (view != MAP_FAILED) image->bytes = {static_cast<const std::uint8_t*>(view), size};
    }
    close(backing);
  }
#endif
  // macOS and filesystems without sendfile support.
  if (image->bytes.empty()) {
    auto* view = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (view != MAP_FAILED) {
      auto* data = static_cast<std::uint8_t*>(view);
      image->bytes = {data, size};
      if (const auto error = ReadAt(0, {data, size})) return error;
      if (mprotect(view, size, PROT_READ) != 0) return std::nullopt;
    }
  }
#endif
  if (image->bytes.empty()) {
    image->heap.reset(new (std::nothrow) std::uint8_t[size]);
    if (!image->heap) return std::nullopt;
    if (const auto error = ReadAt(0, {image->heap.get(), size})) return error;
    image->bytes = {image->heap.get(), size};
  }
  if (const auto error = CheckUnchanged()) return error;
  image->extent = size;
  snapshot_ = std::move(image);
  return std::nullopt;
}

bool AbcFile::SelectSnapshotPrefix(std::size_t bytes) {
  if (!snapshot_ || !bytes || bytes >= snapshot_->extent ||
      snapshot_->extent != snapshot_->bytes.size()) return false;
  snapshot_->extent = bytes;
  return true;
}

bool AbcFile::IsMapped() const { return snapshot_ && !snapshot_->heap; }

std::span<const std::uint8_t> AbcFile::Snapshot() const {
  if (!snapshot_) return {};
  return snapshot_->bytes.first(snapshot_->extent);
}

std::span<const std::uint8_t> AbcFile::View(std::uint64_t offset, std::size_t length) const {
  const auto bytes = Snapshot();
  if (offset > bytes.size() || length > bytes.size() - offset) return {};
  return bytes.subspan(static_cast<std::size_t>(offset), length);
}

std::optional<FileError> AbcFile::ReadAt(std::uint64_t offset,
                                         std::span<std::uint8_t> bytes) const {
  if (offset > Size() || bytes.size() > Size() - offset) {
    return FileError::kBounds;
  }
  if (snapshot_) {
    if (!bytes.empty()) std::memcpy(bytes.data(), snapshot_->bytes.data() + offset, bytes.size());
    return std::nullopt;
  }
  while (!bytes.empty()) {
#if defined(_WIN32)
    // Each reader owns a completion event. No worker depends on the shared
    // handle's position or observes another worker's completion.
    static thread_local const detail::WindowsHandle ready(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    OVERLAPPED request{};
    request.hEvent = ready.Get();
    request.Offset = static_cast<DWORD>(offset);
    request.OffsetHigh = static_cast<DWORD>(offset >> 32);
    const auto length = static_cast<DWORD>(std::min(bytes.size(), kStreamBytes));
    DWORD count = 0;
    if (ready && ResetEvent(ready.Get())) {
      const bool started = ReadFile(handle_, bytes.data(), length, nullptr, &request) ||
          GetLastError() == ERROR_IO_PENDING;
      if (started && !GetOverlappedResult(handle_, &request, &count, TRUE)) count = 0;
    }
#else
    const auto count =
        pread(fd_, bytes.data(), std::min(bytes.size(), kStreamBytes),
              static_cast<off_t>(offset));
    if (count < 0 && errno == EINTR) continue;
#endif
    if (count <= 0) {
      read_failed_.store(true, std::memory_order_relaxed);
      return FileError::kRead;
    }
    const auto consumed = static_cast<std::size_t>(count);
    bytes = bytes.subspan(consumed);
    offset += consumed;
  }
  return std::nullopt;
}

std::optional<FileError> AbcFile::CheckUnchanged() const {
#if defined(_WIN32)
  Stamp current{};
  if (const auto error = ReadStamp(current)) return error;
  if (current != stamp_) return FileError::kChanged;
#else
  struct stat current {};
  if (fstat(fd_, &current) != 0) return FileError::kStat;
  if (current.st_size != stamp_.st_size || current.st_ino != stamp_.st_ino ||
      current.st_dev != stamp_.st_dev ||
      !SameFileTimes(current, stamp_)) {
    return FileError::kChanged;
  }
#endif
  return std::nullopt;
}

namespace {
std::variant<Sha256, FileError> HashContent(const AbcFile& file, FileFingerprint* metadata) {
  if (const auto error = file.CheckUnchanged()) return *error;
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> digest(
      EVP_MD_CTX_new(), &EVP_MD_CTX_free);
  if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1) {
    return FileError::kHash;
  }
  Sha256 hash;
  const auto size = file.Size();
  const auto snapshot = file.Snapshot();
  if (metadata) {
    metadata->size = size;
    metadata->adler32 = kAdlerSeed;
  }
  std::array<std::uint8_t, kStreamBytes> buffer;
  for (std::uint64_t offset = 0; offset < size;) {
    const auto count = static_cast<std::size_t>(
        std::min<std::uint64_t>(buffer.size(), size - offset));
    std::span<const std::uint8_t> chunk;
    if (!snapshot.empty()) {
      chunk = {snapshot.data() + offset, count};
    } else {
      auto target = std::span(buffer).first(count);
      if (const auto error = file.ReadAt(offset, target)) return *error;
      chunk = target;
    }
    if (EVP_DigestUpdate(digest.get(), chunk.data(), chunk.size()) != 1) {
      return FileError::kHash;
    }
    if (metadata) {
      if (offset == 0) {
        metadata->prefix_size = std::min(metadata->prefix.size(), chunk.size());
        std::copy_n(chunk.begin(), metadata->prefix_size, metadata->prefix.begin());
      }
      const auto skip = static_cast<std::size_t>(
          offset < kChecksumStart
              ? std::min<std::uint64_t>(kChecksumStart - offset, chunk.size())
              : 0);
      const auto payload = chunk.subspan(skip);
      metadata->adler32 = static_cast<std::uint32_t>(adler32(
          metadata->adler32, payload.data(), static_cast<uInt>(payload.size())));
    }
    offset += count;
  }
  unsigned int digest_size = 0;
  if (EVP_DigestFinal_ex(digest.get(), hash.bytes.data(),
                         &digest_size) != 1 ||
      digest_size != hash.bytes.size()) {
    return FileError::kHash;
  }
  if (const auto error = file.CheckUnchanged()) return *error;
  return hash;
}
}  // namespace

std::variant<Sha256, FileError> ContentDigest(const AbcFile& file) {
  return HashContent(file, nullptr);
}

std::variant<FileFingerprint, FileError> AbcFile::Fingerprint() const {
  FileFingerprint result;
  const auto digest = HashContent(*this, &result);
  if (const auto* error = std::get_if<FileError>(&digest)) return *error;
  result.sha256 = std::get<Sha256>(digest);
  return result;
}

}  // namespace abcd::corpus
