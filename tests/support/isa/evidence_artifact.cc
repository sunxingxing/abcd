// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "evidence_artifact.h"

#include <openssl/evp.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <memory>
#include <random>
#include <stdexcept>
#include <system_error>

namespace isa_oracle {
namespace {
namespace fs = std::filesystem;
using File = std::unique_ptr<std::FILE, decltype(&std::fclose)>;

File Open(const fs::path& path, bool create) {
#ifdef _WIN32
  std::FILE* file = nullptr;
  const int error = _wfopen_s(&file, path.c_str(), create ? L"wbx" : L"rb");
#else
  auto* file = std::fopen(path.c_str(), create ? "wbx" : "rb");
  const int error = errno;
#endif
  if (!file)
    throw fs::filesystem_error(create ? "create artifact" : "open artifact", path,
                               std::error_code(error, std::generic_category()));
  return File(file, &std::fclose);
}

std::string StreamDigest(const fs::path& path, std::FILE* output) {
  if (!fs::is_regular_file(path)) throw std::invalid_argument("expected a regular artifact file");
  auto input = Open(path, false);
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1)
    throw std::runtime_error("cannot initialize SHA-256");

  std::array<unsigned char, 64 * 1024> buffer;
  for (;;) {
    const auto count = std::fread(buffer.data(), 1, buffer.size(), input.get());
    if (std::ferror(input.get())) throw std::runtime_error("artifact read failed");
    if (count) {
      if (output && std::fwrite(buffer.data(), 1, count, output) != count)
        throw std::runtime_error("artifact write failed");
      if (EVP_DigestUpdate(context.get(), buffer.data(), count) != 1)
        throw std::runtime_error("cannot update SHA-256");
    }
    if (std::feof(input.get())) break;
    if (!count) throw std::runtime_error("artifact read made no progress");
  }
  if (std::fclose(input.release()) != 0) throw std::runtime_error("artifact input close failed");

  std::array<unsigned char, 32> digest;
  unsigned int length = 0;
  if (EVP_DigestFinal_ex(context.get(), digest.data(), &length) != 1 || length != digest.size())
    throw std::runtime_error("cannot finish SHA-256");
  constexpr char hex[] = "0123456789abcdef";
  std::string result;
  result.reserve(2 * digest.size());
  for (const auto byte : digest) {
    result.push_back(hex[byte >> 4]);
    result.push_back(hex[byte & 15]);
  }
  return result;
}

Json Description(const fs::path& path, const std::string& digest) {
  const auto utf8 = path.u8string();
  return {{"path", std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size())},
          {"sha256", digest}};
}

// Only remove a staging file after this instance has acquired it exclusively.
struct StagedFile {
  fs::path path;
  File stream;

  explicit StagedFile(const fs::path& directory)
      : path(directory / (".artifact-" + std::to_string(std::random_device{}()) + ".tmp")),
        stream(Open(path, true)) {}
  ~StagedFile() {
    stream.reset();
    std::error_code error;
    fs::remove(path, error);
  }
};
}  // namespace

std::string FileDigest(const fs::path& file) {
  return StreamDigest(file, nullptr);
}

Json DescribeArtifact(const fs::path& file) {
  const auto resolved = fs::canonical(file);
  return Description(resolved, FileDigest(resolved));
}

Json CopyArtifact(const fs::path& directory, const fs::path& label, const fs::path& file) {
  const auto name = label.u8string();
  if (label.empty() || label.has_root_path() || label.has_parent_path() ||
      label == "." || label == ".." || name.find_first_of(u8"/\\:") != name.npos ||
      name.find(u8'\0') != name.npos)
    throw std::invalid_argument("expected a single artifact filename");
  const auto root = fs::canonical(directory);
  const auto target = root / label;
  StagedFile staged(root);
  const auto digest = StreamDigest(file, staged.stream.get());
  const bool failed = std::ferror(staged.stream.get()) != 0;
  if (std::fclose(staged.stream.release()) != 0 || failed)
    throw std::runtime_error("artifact output close failed");

  auto description = Description(target, digest);
  // Unlike rename, linking cannot replace a competing writer's destination.
  fs::create_hard_link(staged.path, target);
  return description;
}
}  // namespace isa_oracle
