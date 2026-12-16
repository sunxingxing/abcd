// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "record_source_cache.h"
#include "abcd/corpus/content_digest.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <span>
#include <vector>

#include <openssl/evp.h>

#if defined(_WIN32)
#include "../src/corpus/windows_file.h"
#include <psapi.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <link.h>
#endif
#endif

namespace abcd::tools {
namespace {
namespace fs = std::filesystem;
constexpr std::size_t kSlotsPerDirectory = 64;
constexpr std::size_t kDigestBytes = sizeof(corpus::Sha256::bytes);
constexpr std::size_t kRecordBytes = sizeof(abc::EntityOffset::value);
constexpr std::size_t kKeyBytes = kDigestBytes + kRecordBytes + 1;
constexpr std::size_t kHeaderBytes = kKeyBytes + kDigestBytes;
using Header = std::array<std::uint8_t, kHeaderBytes>;

std::optional<corpus::Sha256> Digest(std::span<const std::uint8_t> prefix, std::string_view text = {},
                                     std::string_view body = {}) {
  const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  corpus::Sha256 hash;
  unsigned size = 0;
  if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1 ||
      EVP_DigestUpdate(context.get(), prefix.data(), prefix.size()) != 1 ||
      (!text.empty() && EVP_DigestUpdate(context.get(), text.data(), text.size()) != 1) ||
      (!body.empty() && EVP_DigestUpdate(context.get(), body.data(), body.size()) != 1) ||
      EVP_DigestFinal_ex(context.get(), hash.bytes.data(), &size) != 1 || size != hash.bytes.size()) return {};
  return hash;
}

Header CacheHeader(const corpus::Sha256& key, abc::EntityOffset record, SourceLanguage language) {
  Header header{};
  std::ranges::copy(key.bytes, header.begin());
  auto value = record.value;
  for (std::size_t i = 0; i < kRecordBytes; ++i) {
    header[kDigestBytes + i] = static_cast<std::uint8_t>(value);
    value >>= 8;
  }
  header[kKeyBytes - 1] = static_cast<std::uint8_t>(language);
  return header;
}

bool EngineLibrary(const fs::path& path) {
  const auto name = path.filename().u8string();
  return name.starts_with(u8"libabcd_") || name.starts_with(u8"abcd_");
}

std::vector<fs::path> EngineImages() {
  std::vector<fs::path> images;
#if defined(_WIN32)
  std::vector<HMODULE> modules(32);
  DWORD bytes = 0;
  const auto collect = [&] {
    return K32EnumProcessModules(GetCurrentProcess(), modules.data(),
        static_cast<DWORD>(modules.size() * sizeof(HMODULE)), &bytes);
  };
  if (!collect()) return {};
  if (bytes / sizeof(HMODULE) > modules.size()) {
    modules.resize(bytes / sizeof(HMODULE));
    if (!collect() || bytes / sizeof(HMODULE) > modules.size()) return {};
  }
  const auto executable = GetModuleHandleW(nullptr);
  for (std::size_t i = 0; i < bytes / sizeof(HMODULE); ++i) {
    std::wstring name(512, L'\0');
    DWORD length = GetModuleFileNameW(modules[i], name.data(), static_cast<DWORD>(name.size()));
    if (length == name.size()) {
      name.resize(32768);
      length = GetModuleFileNameW(modules[i], name.data(), static_cast<DWORD>(name.size()));
    }
    if (!length || length == name.size()) return {};
    name.resize(length);
    fs::path path(name);
    if (modules[i] == executable || EngineLibrary(path)) images.push_back(std::move(path));
  }
#elif defined(__APPLE__)
  for (std::uint32_t i = 0, count = _dyld_image_count(); i < count; ++i) {
    const auto* name = _dyld_get_image_name(i);
    if (!name) return {};
    fs::path path(name);
    if (i == 0 || EngineLibrary(path)) images.push_back(std::move(path));
  }
#else
  images.emplace_back("/proc/self/exe");
  dl_iterate_phdr([](dl_phdr_info* image, std::size_t, void* context) {
    if (!image->dlpi_name || !*image->dlpi_name) return 0;
    fs::path path(image->dlpi_name);
    if (EngineLibrary(path)) static_cast<std::vector<fs::path>*>(context)->push_back(std::move(path));
    return 0;
  }, &images);
#endif
  return images;
}

std::optional<corpus::Sha256> CacheKey(const corpus::Sha256& input) {
  const auto images = EngineImages();
  if (images.empty()) return {};
  std::vector<corpus::Sha256> hashes;
  hashes.reserve(images.size());
  for (const auto& image : images) {
    std::error_code error;
    const auto path = fs::canonical(image, error);
    if (error) return {};
    auto opened = corpus::AbcFile::Open(path);
    const auto* file = std::get_if<std::unique_ptr<corpus::AbcFile>>(&opened);
    if (!file) return {};
    const auto stamp = corpus::ContentDigest(**file);
    const auto* fingerprint = std::get_if<corpus::Sha256>(&stamp);
    if (!fingerprint) return {};
    hashes.push_back(*fingerprint);
  }
  std::ranges::sort(hashes);
  std::vector<std::uint8_t> key(input.bytes.begin(), input.bytes.end());
  for (const auto& hash : hashes) key.insert(key.end(), hash.bytes.begin(), hash.bytes.end());
  return Digest(key, "abcd/verified-record/1");
}

fs::path CacheRoot() {
#if defined(_WIN32)
  if (const auto* path = _wgetenv(L"ABCD_CACHE_DIR"))
    return std::wstring_view(path) == L"off" ? fs::path{} : fs::path(path);
  if (const auto* local = _wgetenv(L"LOCALAPPDATA")) return fs::path(local) / "abcd";
#else
  if (const auto* path = std::getenv("ABCD_CACHE_DIR"))
    return std::string_view(path) == "off" ? fs::path{} : fs::path(path);
#if defined(__APPLE__)
  if (const auto* home = std::getenv("HOME")) return fs::path(home) / "Library" / "Caches" / "abcd";
#else
  if (const auto* local = std::getenv("XDG_CACHE_HOME"); local && *local) return fs::path(local) / "abcd";
  if (const auto* home = std::getenv("HOME")) return fs::path(home) / ".cache" / "abcd";
#endif
#endif
  return {};
}

bool PrivateDirectory(const fs::path& path) {
#if defined(_WIN32)
  std::error_code error;
  fs::create_directory(path, error);
  corpus::detail::WindowsHandle handle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  return handle && corpus::detail::WindowsPlainFile(handle.Get(), true);
#else
  if (mkdir(path.c_str(), S_IRWXU) != 0 && errno != EEXIST) return false;
  struct stat stamp{};
  return lstat(path.c_str(), &stamp) == 0 && S_ISDIR(stamp.st_mode) &&
      stamp.st_uid == geteuid() && !(stamp.st_mode & (S_IRWXG | S_IRWXO));
#endif
}

// A cache slot is disposable. An interrupted write leaves either a valid
// matching payload or a miss; it never reaches final source publication.
void WriteSlot(const fs::path& path, const Header& header, std::string_view text, std::string_view body = {}) {
#if defined(_WIN32)
  corpus::detail::WindowsHandle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
      OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  BY_HANDLE_FILE_INFORMATION stamp{};
  if (!file || !corpus::detail::WindowsPlainFile(file.Get()) ||
      !GetFileInformationByHandle(file.Get(), &stamp) || stamp.nNumberOfLinks != 1 ||
      !SetEndOfFile(file.Get())) return;
  DWORD written = 0;
  if (!WriteFile(file.Get(), header.data(), static_cast<DWORD>(header.size()), &written, nullptr) ||
      written != header.size()) return;
  if (!text.empty() && (!WriteFile(file.Get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) ||
      written != text.size())) return;
  if (!body.empty()) WriteFile(file.Get(), body.data(), static_cast<DWORD>(body.size()), &written, nullptr);
#else
  const auto close_fd = [](const int* fd) { close(*fd); };
  const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK,
      S_IRUSR | S_IWUSR);
  if (fd < 0) return;
  const std::unique_ptr<const int, decltype(close_fd)> lease(&fd, close_fd);
  struct stat stamp{};
  if (fstat(fd, &stamp) != 0 || !S_ISREG(stamp.st_mode) || stamp.st_nlink != 1 ||
      flock(fd, LOCK_EX | LOCK_NB) != 0 || ftruncate(fd, 0) != 0) return;
  const auto write_all = [fd](std::string_view bytes) {
    while (!bytes.empty()) {
      const auto written = write(fd, bytes.data(), bytes.size());
      if (written < 0 && errno == EINTR) continue;
      if (written <= 0) return false;
      bytes.remove_prefix(static_cast<std::size_t>(written));
    }
    return true;
  };
  if (write_all({reinterpret_cast<const char*>(header.data()), header.size()}) && write_all(text)) write_all(body);
#endif
}
}  // namespace

std::optional<RecordSourceCache> RecordSourceCache::Open(const corpus::Sha256& input) {
  auto root = CacheRoot();
  if (root.empty() || !root.is_absolute()) return {};
  std::error_code error;
  fs::create_directories(root, error);
  if (error) return {};
  root /= "records-v1";
  if (!PrivateDirectory(root)) return {};
  const auto key = CacheKey(input);
  if (!key) return {};
  return RecordSourceCache(std::move(root), *key);
}

fs::path RecordSourceCache::Slot(std::size_t index) const {
  // Slot selection is only a placement hint. The header and payload digest
  // still verify the complete engine/input key, entity offset and language.
  const auto salt = (std::size_t{key_.bytes[0]} << 8) | key_.bytes[1];
  const auto slot = (RecordCacheSlots::Slot(index) ^ salt) % RecordCacheSlots::kCount;
  return root_ / std::to_string(slot / kSlotsPerDirectory) / (std::to_string(slot) + ".record");
}

std::optional<CachedRecordSource> RecordSourceCache::Load(std::size_t index, abc::EntityOffset record) const {
  const auto path = Slot(index);
  if (path.empty()) return {};
  // A cache directory is user-owned data. Avoid traversing a link at a slot's
  // directory and use the existing regular-file reader to reject file links.
  std::error_code error;
  if (!fs::is_directory(fs::symlink_status(path.parent_path(), error))) return {};
  auto opened = corpus::AbcFile::Open(path);
  const auto* owned = std::get_if<std::unique_ptr<corpus::AbcFile>>(&opened);
  if (!owned) return {};
  const auto& file = **owned;
  const auto size = file.Size();
  if (size <= kHeaderBytes || size - kHeaderBytes > kMaxSourceBytes) return {};
  Header stored;
  if (file.ReadAt(0, stored)) return {};
  const auto language = static_cast<SourceLanguage>(stored[kKeyBytes - 1]);
  switch (language) {
    case SourceLanguage::kModule: case SourceLanguage::kScript:
    case SourceLanguage::kCommonJs: case SourceLanguage::kArkTs: break;
    default: return {};
  }
  const auto expected = CacheHeader(key_, record, language);
  if (!std::equal(stored.begin(), stored.begin() + kKeyBytes, expected.begin())) return {};
  std::string text(static_cast<std::size_t>(size - kHeaderBytes), '\0');
  if (file.ReadAt(kHeaderBytes, {reinterpret_cast<std::uint8_t*>(text.data()), text.size()}) ||
      file.CheckUnchanged()) return {};
  const auto digest = Digest(std::span(expected).first<kKeyBytes>(), text);
  if (!digest || !std::equal(digest->bytes.begin(), digest->bytes.end(), stored.begin() + kKeyBytes)) return {};
  return CachedRecordSource{language, std::move(text)};
}

void RecordSourceCache::Store(std::size_t index, abc::EntityOffset record, SourceLanguage language,
                              std::string_view prefix, std::string_view text) const {
  if ((prefix.empty() && text.empty()) || prefix.size() > kMaxSourceBytes ||
      text.size() > kMaxSourceBytes - prefix.size()) return;
  const auto path = Slot(index);
  if (path.empty() || !PrivateDirectory(path.parent_path())) return;
  auto header = CacheHeader(key_, record, language);
  const auto digest = Digest(std::span(header).first<kKeyBytes>(), prefix, text);
  if (!digest) return;
  std::ranges::copy(digest->bytes, header.begin() + kKeyBytes);
  WriteSlot(path, header, prefix, text);
}
// Site lists have their own namespace and replacement slots. Keying on
// both ABC and engine prevents reuse across instruction schema changes.
namespace {
Header SiteHeader(const corpus::Sha256& key) {
  return CacheHeader(key, abc::EntityOffset{1}, static_cast<SourceLanguage>(0xff));
}
fs::path SitePath(const fs::path& root, const corpus::Sha256& key) {
  return root / ("sites-" + std::to_string(key.bytes.front() % 8) + ".bin");
}
}  // namespace

std::string RecordSourceCache::LoadSites(std::uint64_t input_size) const {
  auto opened = corpus::AbcFile::Open(SitePath(root_, key_));
  const auto* owned = std::get_if<std::unique_ptr<corpus::AbcFile>>(&opened);
  if (!owned) return {};
  const auto& file = **owned;
  Header stored;
  const auto expected = SiteHeader(key_);
  if (file.Size() <= stored.size() || file.Size() - stored.size() > input_size ||
      file.ReadAt(0, stored) ||
      !std::equal(stored.begin(), stored.begin() + kKeyBytes, expected.begin())) return {};
  std::string data(static_cast<std::size_t>(file.Size() - stored.size()), 0);
  if (file.ReadAt(stored.size(), {reinterpret_cast<std::uint8_t*>(data.data()), data.size()}) ||
      file.CheckUnchanged()) return {};
  const auto digest = Digest(std::span(expected).first<kKeyBytes>(), data);
  if (!digest || !std::equal(digest->bytes.begin(), digest->bytes.end(), stored.begin() + kKeyBytes)) return {};
  return data;
}

void RecordSourceCache::StoreSites(std::string_view data) const {
  if (data.empty() || data.size() > UINT32_MAX) return;
  auto header = SiteHeader(key_);
  const auto digest = Digest(std::span(header).first<kKeyBytes>(), data);
  if (!digest) return;
  std::ranges::copy(digest->bytes, header.begin() + kKeyBytes);
  WriteSlot(SitePath(root_, key_), header, data);
}
}  // namespace abcd::tools
