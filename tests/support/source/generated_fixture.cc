// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "generated_fixture.h"

#include "cli_fixture.h"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#include <string_view>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

namespace source_fixture {
namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using Json = nlohmann::ordered_json;
using std::chrono::milliseconds;
using std::string;
using Args = std::vector<string>;

// Workspace changes the process working directory. Protect relative-path
// resolution as well as capture for callers sharing the same test process.
std::mutex workspace_mutex;

string Utf8(const fs::path& path) {
  const auto bytes = path.u8string();
  return {bytes.begin(), bytes.end()};
}

class Digest {
 public:
  Digest() {
    Require(context_ && EVP_DigestInit_ex(context_.get(), EVP_sha256(), nullptr) == 1, "initialize SHA-256");
  }

  void Update(std::string_view bytes) {
    Require(EVP_DigestUpdate(context_.get(), bytes.data(), bytes.size()) == 1, "update SHA-256");
  }

  string Finish() {
    std::array<unsigned char, 32> hash{};
    unsigned size = 0;
    Require(EVP_DigestFinal_ex(context_.get(), hash.data(), &size) == 1 && size == hash.size(), "finish SHA-256");
    constexpr char hex[] = "0123456789abcdef";
    string text;
    for (auto byte : hash) {
      text += hex[byte >> 4];
      text += hex[byte & 15];
    }
    return text;
  }

 private:
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context_{EVP_MD_CTX_new(), EVP_MD_CTX_free};
};

string SourceDigest(const string& output) {
  Digest digest;
  digest.Update(output);
  return digest.Finish();
}

Json Identity(const fs::path& generator, const Args& args) {
  const auto path = fs::canonical(generator);
  Require(fs::is_regular_file(path), "expected a regular fixture producer");
  std::ifstream binary(path, std::ios::binary);
  Require(binary.good(), "open fixture producer " + Utf8(path));
  Digest digest;
  std::array<char, 65536> buffer;
  do {
    binary.read(buffer.data(), buffer.size());
    digest.Update({buffer.data(), static_cast<std::size_t>(binary.gcount())});
  } while (binary);
  Require(binary.eof() && !binary.bad(), "read fixture producer " + Utf8(path));
  return {{"executable", Utf8(path)}, {"args", args}, {"binary", digest.Finish()}};
}

string Generate(const fs::path& generator, const Args& args, std::size_t max_bytes, milliseconds timeout = {}) {
  const auto executable = fs::absolute(generator);
  Args command{executable.string()};
#ifdef _WIN32
  Require(fs::path(command.front()) == executable, "unrepresentable producer path");
#endif
  for (const auto& arg : args) {
    Require(arg.find('\0') == string::npos, "embedded null in producer argument");
#ifdef _WIN32
    // RunChecked converts native narrow arguments to wide strings for CreateProcessW.
    const fs::path native(std::u8string(arg.begin(), arg.end()));
    command.push_back(native.string());
    Require(Utf8(fs::path(command.back())) == arg, "unrepresentable producer argument");
#else
    command.push_back(arg);
#endif
  }
  cli_fixture::Workspace capture;
  auto output = timeout.count() == 0 ? cli_fixture::RunChecked(command)
                                     : cli_fixture::RunChecked(command, timeout);
  Require(output.size() <= max_bytes, "generated source exceeds consumer limit");
  return output;
}

void Store(const fs::path& destination, const string& contents) {
  // Exclusive creation gives this invocation cleanup ownership even if
  // producers in other processes publish to the same directory.
  std::random_device random;
  auto temporary = destination;
  temporary += "." + std::to_string(random()) + "." + std::to_string(random()) + ".tmp";
#ifdef _WIN32
  std::FILE* file = nullptr;
  const int error = _wfopen_s(&file, temporary.c_str(), L"wbx");
#else
  auto* file = std::fopen(temporary.c_str(), "wbx");
  const int error = file ? 0 : errno;
#endif
  if (!file) throw fs::filesystem_error("create temporary fixture", temporary,
                                        std::error_code(error, std::generic_category()));
  try {
    const auto count = std::fwrite(contents.data(), 1, contents.size(), file);
    const int closed = std::fclose(file);
    Require(count == contents.size() && closed == 0, "write generated fixture");
    fs::rename(temporary, destination);
  } catch (...) {
    std::error_code ignored;
    fs::remove(temporary, ignored);
    throw;
  }
}
}  // namespace

fs::path Publication() {
  const std::lock_guard lock(workspace_mutex);
#ifdef _WIN32
  const auto* path = _wgetenv(L"ABCD_SOURCE_FIXTURE");
#else
  const auto* path = std::getenv("ABCD_SOURCE_FIXTURE");
#endif
  return path && *path ? fs::absolute(path) : fs::path{};
}

string Read(const fs::path& generator, const Args& args, std::size_t max_bytes, const fs::path& publication) {
  const std::lock_guard lock(workspace_mutex);
  auto standalone = [&] {
    auto output = Generate(generator, args, max_bytes);
    // Published output is validated by JSON encoding/decoding. Enforce UTF-8
    // on the direct path as well, without normalizing CRLF or embedded nulls.
    static_cast<void>(Json(output).dump());
    return output;
  };
  if (publication.empty()) return standalone();

  Require(fs::exists(publication), "ENOENT: missing source fixture " + Utf8(publication));
  auto artifact = Json::parse(cli_fixture::Read(publication));
  Require(artifact.at("version") == 1, "unexpected source fixture version");
  const auto& identity = artifact.at("identity");
  const auto current = Identity(generator, args);
  Require(identity.at("executable") == current.at("executable"), "wrong fixture producer");
  Require(identity.at("binary") == current.at("binary"), "stale producer");
  if (identity.at("args") != current.at("args")) return standalone();

  auto& output = artifact.at("stdout").get_ref<string&>();
  Require(artifact.at("digest").get_ref<const string&>() == SourceDigest(output), "damaged generated source");
  Require(output.size() <= max_bytes, "generated source exceeds consumer limit");
  return std::move(output);
}

void Publish(const fs::path& publication, std::size_t max_bytes, milliseconds timeout,
             const fs::path& generator, const Args& args) {
  const std::lock_guard lock(workspace_mutex);
  Require(!publication.empty(), "empty source fixture path");
  const auto destination = fs::absolute(publication);
  const auto producer = fs::absolute(generator);
  fs::create_directories(destination.parent_path());
  if (fs::exists(destination)) {
    Require(!fs::is_directory(destination), "source fixture is a directory");
    Require(!fs::exists(producer) || !fs::equivalent(destination, producer), "fixture would replace producer");
  }
  // A failed or timed-out producer must not leave the previous success available.
  fs::remove(destination);
  const auto before = Identity(producer, args);
  auto output = Generate(producer, args, max_bytes, timeout);
  Require(Identity(producer, args) == before, "producer changed during generation");
  Json artifact{{"version", 1}, {"identity", before}, {"digest", SourceDigest(output)}};
  artifact["stdout"] = std::move(output);
  Store(destination, artifact.dump());
}
}  // namespace source_fixture
