// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "record_source_cache.h"
#include "abcd/corpus/content_digest.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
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
#include <mach-o/loader.h>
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
// Coalesce small slots without allocating or copying large source bodies.
using SmallSlot = std::array<std::uint8_t, 4096>;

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

// Build identity comes from the linked, loaded module, never from the
// source revision or a writable cache sidecar. Fall back per image for
// toolchains without a sufficiently long build identifier.
using BuildId = std::span<const std::uint8_t>;
#if defined(_WIN32)
BuildId LinkedId(HMODULE module) {
  MODULEINFO info{};
  if (!K32GetModuleInformation(GetCurrentProcess(), module, &info, sizeof(info))) return {};
  const auto* base = static_cast<const std::uint8_t*>(info.lpBaseOfDll);
  const auto view = [&](std::size_t offset, std::size_t size) -> BuildId {
    if (!offset || offset > info.SizeOfImage || size > info.SizeOfImage - offset) return {};
    MEMORY_BASIC_INFORMATION page{};
    if (!VirtualQuery(base + offset, &page, sizeof(page)) || page.State != MEM_COMMIT ||
        (page.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
        size > page.RegionSize - (base + offset - static_cast<const std::uint8_t*>(page.BaseAddress))) return {};
    return {base + offset, size};
  };
  if (info.SizeOfImage < sizeof(IMAGE_DOS_HEADER)) return {};
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return {};
  const auto nt = view(static_cast<std::size_t>(dos->e_lfanew), sizeof(IMAGE_NT_HEADERS));
  if (nt.empty()) return {};
  IMAGE_NT_HEADERS headers;
  std::memcpy(&headers, nt.data(), sizeof(headers));
  if (headers.Signature != IMAGE_NT_SIGNATURE ||
      headers.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_DEBUG) return {};
  const auto debug = headers.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
  auto entries = view(debug.VirtualAddress, debug.Size);
  while (entries.size() >= sizeof(IMAGE_DEBUG_DIRECTORY)) {
    IMAGE_DEBUG_DIRECTORY entry;
    std::memcpy(&entry, entries.data(), sizeof(entry));
    entries = entries.subspan(sizeof(entry));
    if (entry.Type != IMAGE_DEBUG_TYPE_CODEVIEW || entry.SizeOfData < 24) continue;
    const auto cv = view(entry.AddressOfRawData, 24);
    // RSDS stores the PDB GUID and incremental link age before the path.
    if (!cv.empty() && std::memcmp(cv.data(), "RSDS", 4) == 0) return cv.subspan(4);
  }
  return {};
}
#elif defined(__APPLE__)
BuildId LinkedId(const mach_header* header) {
  if (!header || header->magic != MH_MAGIC_64) return {};
  auto commands = BuildId(reinterpret_cast<const std::uint8_t*>(header) + sizeof(mach_header_64),
                          header->sizeofcmds);
  while (commands.size() >= sizeof(load_command)) {
    load_command entry;
    std::memcpy(&entry, commands.data(), sizeof(entry));
    if (entry.cmdsize < sizeof(entry) || entry.cmdsize > commands.size()) break;
    if (entry.cmd == LC_UUID && entry.cmdsize == sizeof(uuid_command))
      return commands.subspan(offsetof(uuid_command, uuid), 16);
    commands = commands.subspan(entry.cmdsize);
  }
  return {};
}
#else
BuildId LinkedId(const dl_phdr_info& image) {
  const std::span segments(image.dlpi_phdr, image.dlpi_phnum);
  for (const auto& note : segments) {
    if (note.p_type != PT_NOTE || !note.p_filesz) continue;
    const bool loaded = std::ranges::any_of(segments, [&](const auto& load) {
      return load.p_type == PT_LOAD && (load.p_flags & PF_R) && note.p_vaddr >= load.p_vaddr &&
          load.p_filesz >= note.p_filesz && note.p_vaddr - load.p_vaddr <= load.p_filesz - note.p_filesz;
    });
    if (!loaded) continue;
    auto bytes = BuildId(reinterpret_cast<const std::uint8_t*>(image.dlpi_addr + note.p_vaddr), note.p_filesz);
    while (bytes.size() >= sizeof(ElfW(Nhdr))) {
      ElfW(Nhdr) entry;
      std::memcpy(&entry, bytes.data(), sizeof(entry));
      bytes = bytes.subspan(sizeof(entry));
      const auto aligned = [](std::uint32_t n) { return (std::uint64_t{n} + 3) & ~std::uint64_t{3}; };
      const auto name = aligned(entry.n_namesz), data = aligned(entry.n_descsz);
      if (name + data > bytes.size()) break;
      if (entry.n_type == NT_GNU_BUILD_ID && entry.n_namesz == 4 &&
          std::memcmp(bytes.data(), "GNU", 4) == 0) return bytes.subspan(name, entry.n_descsz);
      bytes = bytes.subspan(name + data);
    }
  }
  return {};
}
#endif

struct EngineImage {
  fs::path path;
  std::optional<corpus::Sha256> fingerprint;
  EngineImage(fs::path name, BuildId id) : path(std::move(name)) {
    if (id.size() >= 16 && std::ranges::any_of(id.first(16), [](auto b) { return b != 0; }))
      fingerprint = Digest(id, "abcd/linked-image/1");
  }
};

std::vector<EngineImage> EngineImages() {
  std::vector<EngineImage> images;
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
    if (modules[i] == executable || EngineLibrary(path)) images.emplace_back(std::move(path), LinkedId(modules[i]));
  }
#elif defined(__APPLE__)
  for (std::uint32_t i = 0, count = _dyld_image_count(); i < count; ++i) {
    const auto* name = _dyld_get_image_name(i);
    if (!name) return {};
    fs::path path(name);
    if (i == 0 || EngineLibrary(path)) images.emplace_back(std::move(path), LinkedId(_dyld_get_image_header(i)));
  }
#else
  dl_iterate_phdr([](dl_phdr_info* image, std::size_t, void* context) {
    auto& result = *static_cast<std::vector<EngineImage>*>(context);
    const bool executable = result.empty();
    fs::path path(executable ? "/proc/self/exe" : (image->dlpi_name ? image->dlpi_name : ""));
    if (executable || EngineLibrary(path)) result.emplace_back(std::move(path), LinkedId(*image));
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
    if (image.fingerprint) {
      hashes.push_back(*image.fingerprint);
      continue;
    }
    std::error_code error;
    const auto path = fs::canonical(image.path, error);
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

struct CacheFile {
  fs::path path;
#if defined(_WIN32)
  auto Open() const { return corpus::AbcFile::Open(path); }
#else
  int directory;
  auto Open() const { return corpus::AbcFile::OpenAt(directory, path); }
#endif
};

// Pin verified directories for one export. Never reuse a path-only trust decision.
struct CacheDirectory {
#if defined(_WIN32)
  fs::path path;
  std::optional<corpus::detail::WindowsHandle> handle;
  bool Pin(const fs::path& name, const CacheDirectory* parent = nullptr) {
    path = parent ? parent->path / name : name;
    const auto open = [&] {
      return corpus::detail::WindowsHandle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
          FILE_SHARE_READ, nullptr, OPEN_EXISTING,
          FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    };
    handle.emplace(open());
    if (!*handle) {
      std::error_code error;
      fs::create_directory(path, error);
      handle.emplace(open());
    }
    return *handle && corpus::detail::WindowsPlainFile(handle->Get(), true);
  }
  CacheFile File(const fs::path& name) const { return {path / name}; }
#else
  int fd = -1;
  ~CacheDirectory() { if (fd >= 0) close(fd); }
  bool Pin(const fs::path& name, const CacheDirectory* parent = nullptr) {
    const int base = parent ? parent->fd : AT_FDCWD;
    constexpr int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
    fd = openat(base, name.c_str(), flags);
    if (fd < 0 && errno == ENOENT) {
      if (mkdirat(base, name.c_str(), S_IRWXU) != 0 && errno != EEXIST) return false;
      fd = openat(base, name.c_str(), flags);
    }
    struct stat stamp{};
    return fd >= 0 && fstat(fd, &stamp) == 0 && S_ISDIR(stamp.st_mode) &&
        stamp.st_uid == geteuid() && !(stamp.st_mode & (S_IRWXG | S_IRWXO));
  }
  CacheFile File(const fs::path& name) const { return {name, fd}; }
#endif
  CacheDirectory() = default;
  CacheDirectory(const CacheDirectory&) = delete;
  CacheDirectory& operator=(const CacheDirectory&) = delete;
};

// A cache slot is disposable. An interrupted write leaves either a valid
// matching payload or a miss; it never reaches final source publication.
void WriteSlot(const CacheFile& slot, const Header& header, std::string_view text, std::string_view body = {}) {
  SmallSlot buffer;
  std::string_view first(reinterpret_cast<const char*>(header.data()), header.size());
  const auto room = buffer.size() - header.size();
  if (text.size() <= room && body.size() <= room - text.size()) {
    auto* next = std::copy(header.begin(), header.end(), buffer.data());
    if (!text.empty()) std::memcpy(next, text.data(), text.size());
    if (!body.empty()) std::memcpy(next + text.size(), body.data(), body.size());
    first = {reinterpret_cast<const char*>(buffer.data()), header.size() + text.size() + body.size()};
    text = body = {};
  }
#if defined(_WIN32)
  corpus::detail::WindowsHandle file(CreateFileW(slot.path.c_str(), GENERIC_WRITE, 0, nullptr,
      OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  BY_HANDLE_FILE_INFORMATION stamp{};
  if (!file || !corpus::detail::WindowsPlainFile(file.Get()) ||
      !GetFileInformationByHandle(file.Get(), &stamp) || stamp.nNumberOfLinks != 1 ||
      !SetEndOfFile(file.Get())) return;
  DWORD written = 0;
  if (!WriteFile(file.Get(), first.data(), static_cast<DWORD>(first.size()), &written, nullptr) ||
      written != first.size()) return;
  if (!text.empty() && (!WriteFile(file.Get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) ||
      written != text.size())) return;
  if (!body.empty()) WriteFile(file.Get(), body.data(), static_cast<DWORD>(body.size()), &written, nullptr);
#else
  const auto close_fd = [](const int* fd) { close(*fd); };
  const int fd = openat(slot.directory, slot.path.c_str(), O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK,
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
  if (write_all(first) && write_all(text)) write_all(body);
#endif
}
}  // namespace

struct RecordSourceCache::Directories {
  struct Shard {
    std::once_flag once;
    CacheDirectory directory;
    bool valid = false;
  };
  CacheDirectory root;
  std::array<Shard, RecordCacheSlots::kCount / kSlotsPerDirectory> shards;

  std::optional<CacheFile> Record(std::size_t slot) {
    const auto index = slot / kSlotsPerDirectory;
    auto& shard = shards[index];
    std::call_once(shard.once, [&] { shard.valid = shard.directory.Pin(std::to_string(index), &root); });
    if (!shard.valid) return {};
    return shard.directory.File(std::to_string(slot) + ".record");
  }
};

std::optional<RecordSourceCache> RecordSourceCache::Open(const corpus::Sha256& input) {
  auto root = CacheRoot();
  if (root.empty() || !root.is_absolute()) return {};
  std::error_code error;
  fs::create_directories(root, error);
  if (error) return {};
  root /= "records-v1";
  auto directories = std::make_shared<Directories>();
  if (!directories->root.Pin(root)) return {};
  const auto key = CacheKey(input);
  if (!key) return {};
  return RecordSourceCache(std::move(directories), *key);
}

std::size_t RecordSourceCache::Slot(std::size_t index) const {
  // Slot selection is only a placement hint. The header and payload digest
  // still verify the complete engine/input key, entity offset and language.
  const auto salt = (std::size_t{key_.bytes[0]} << 8) | key_.bytes[1];
  return (RecordCacheSlots::Slot(index) ^ salt) % RecordCacheSlots::kCount;
}

std::optional<CachedRecordSource> RecordSourceCache::Load(std::size_t index, abc::EntityOffset record) const {
  const auto slot = directories_->Record(Slot(index));
  if (!slot) return {};
  auto opened = slot->Open();
  const auto* owned = std::get_if<std::unique_ptr<corpus::AbcFile>>(&opened);
  if (!owned) return {};
  const auto& file = **owned;
  const auto size = file.Size();
  if (size <= kHeaderBytes || size - kHeaderBytes > kMaxSourceBytes) return {};
  SmallSlot buffer;
  const bool small = size <= buffer.size();
  if (file.ReadAt(0, std::span(buffer).first(small ? static_cast<std::size_t>(size) : kHeaderBytes))) return {};
  const auto stored = std::span(buffer).first<kHeaderBytes>();
  const auto language = static_cast<SourceLanguage>(stored[kKeyBytes - 1]);
  switch (language) {
    case SourceLanguage::kModule: case SourceLanguage::kScript:
    case SourceLanguage::kCommonJs: case SourceLanguage::kArkTs: break;
    default: return {};
  }
  const auto expected = CacheHeader(key_, record, language);
  if (!std::equal(stored.begin(), stored.begin() + kKeyBytes, expected.begin())) return {};
  const auto length = static_cast<std::size_t>(size - kHeaderBytes);
  std::string text;
  if (small) {
    text.assign(reinterpret_cast<const char*>(buffer.data() + kHeaderBytes), length);
  } else {
    text.resize(length);
    if (file.ReadAt(kHeaderBytes, {reinterpret_cast<std::uint8_t*>(text.data()), length})) return {};
  }
  // Validate exactly the bytes returned to the consumer. A concurrent
  // replacement or a torn read must still match the full key and digest.
  const auto digest = Digest(std::span(expected).first<kKeyBytes>(), text);
  if (!digest || !std::equal(digest->bytes.begin(), digest->bytes.end(), stored.begin() + kKeyBytes)) return {};
  return CachedRecordSource{language, std::move(text)};
}

void RecordSourceCache::Store(std::size_t index, abc::EntityOffset record, SourceLanguage language,
                              std::string_view prefix, std::string_view text) const {
  if ((prefix.empty() && text.empty()) || prefix.size() > kMaxSourceBytes ||
      text.size() > kMaxSourceBytes - prefix.size()) return;
  const auto slot = directories_->Record(Slot(index));
  if (!slot) return;
  auto header = CacheHeader(key_, record, language);
  const auto digest = Digest(std::span(header).first<kKeyBytes>(), prefix, text);
  if (!digest) return;
  std::ranges::copy(digest->bytes, header.begin() + kKeyBytes);
  WriteSlot(*slot, header, prefix, text);
}
// Site lists have their own namespace and replacement slots. Keying on
// both ABC and engine prevents reuse across instruction schema changes.
namespace {
Header SiteHeader(const corpus::Sha256& key) {
  return CacheHeader(key, abc::EntityOffset{1}, static_cast<SourceLanguage>(0xff));
}
CacheFile SitePath(const CacheDirectory& root, const corpus::Sha256& key) {
  return root.File("sites-" + std::to_string(key.bytes.front() % 8) + ".bin");
}
}  // namespace

std::string RecordSourceCache::LoadSites(std::uint64_t input_size) const {
  auto opened = SitePath(directories_->root, key_).Open();
  const auto* owned = std::get_if<std::unique_ptr<corpus::AbcFile>>(&opened);
  if (!owned) return {};
  const auto& file = **owned;
  Header stored;
  const auto expected = SiteHeader(key_);
  if (file.Size() <= stored.size() || file.Size() - stored.size() > input_size ||
      file.ReadAt(0, stored) ||
      !std::equal(stored.begin(), stored.begin() + kKeyBytes, expected.begin())) return {};
  std::string data(static_cast<std::size_t>(file.Size() - stored.size()), 0);
  if (file.ReadAt(stored.size(), {reinterpret_cast<std::uint8_t*>(data.data()), data.size()})) return {};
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
  WriteSlot(SitePath(directories_->root, key_), header, data);
}
}  // namespace abcd::tools
