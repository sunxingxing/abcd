// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "generated_fixture.h"
#include "cli_fixture.h"

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using Json = nlohmann::json;
using namespace std::chrono_literals;

constexpr std::size_t limit = 4096;
constexpr auto source = "function f(){return 42;}";

void Write(const fs::path& path, const std::string& contents) {
  std::ofstream output(path, std::ios::binary);
  output.exceptions(std::ios::failbit | std::ios::badbit);
  output << contents;
  output.close();
}

std::string Digest(const std::string& bytes) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned size = 0;
  Require(EVP_Digest(bytes.data(), bytes.size(), digest, &size, EVP_sha256(), nullptr) == 1,
          "cannot compute SHA-256");
  constexpr char hex[] = "0123456789abcdef";
  std::string result;
  for (unsigned i = 0; i < size; ++i) {
    result += hex[digest[i] >> 4];
    result += hex[digest[i] & 15];
  }
  return result;
}

void ExpectFailure(auto action, std::string_view message = {}) {
  try {
    action();
  } catch (const std::exception& error) {
    Require(std::string_view(error.what()).find(message) != std::string_view::npos, error.what());
    return;
  }
  throw std::runtime_error("expected fixture failure " + std::string(message));
}

// CTest runs in the nested build directory. The copied executable owns
// the counter and failure switch regardless of the caller's working directory.
int Emit(const fs::path& binary, const std::string& mode) {
  const auto directory = binary.parent_path();
  const auto counter = directory / "count";
  const auto count = fs::exists(counter) ? std::stoi(cli_fixture::Read(counter)) : 0;
  Write(counter, std::to_string(count + 1));
  if (fs::exists(directory / "fail")) return 7;
  if (mode == "--slow") std::this_thread::sleep_for(10s);
  std::cout << Json{{"source", source}, {"args", Json::array({mode})}}.dump() << '\n';
  return 0;
}

void CheckPublication(const fs::path& binary) {
  const auto directory = binary.parent_path();
  const auto artifact = directory / "rows.json";
  const auto counter = directory / "count";
  const auto fail = directory / "fail";
  const std::vector<std::string> args{"--emit"};
  auto read = [&](std::size_t bytes = limit) {
    return source_fixture::Read(binary, args, bytes, artifact);
  };
  source_fixture::Publish(artifact, limit, 3s, binary, args);
  const auto expected = read();
  Require(cli_fixture::Read(counter) == "1", "matching mode reran the emitter");
  Require(Json::parse(expected).at("source") == source, expected);
  const auto other = source_fixture::Read(binary, {"--scale"}, limit, artifact);
  Require(Json::parse(other).at("args") == Json::array({"--scale"}), other);
  Require(cli_fixture::Read(counter) == "2", "alternate mode did not run once");
  ExpectFailure([&] { read(1); });

  const auto good = cli_fixture::Read(artifact);
  auto rows = Json::parse(good);
  const auto& identity = rows.at("identity");
  Require(rows.at("version") == 1 && identity.at("args") == Json(args) &&
              fs::equivalent(identity.at("executable").get<std::string>(), binary) &&
              identity.at("binary") == Digest(cli_fixture::Read(binary)) &&
              rows.at("stdout") == expected && rows.at("digest") == Digest(expected),
          "invalid v1 publication");
  rows["stdout"] = expected + "bad";
  Write(artifact, rows.dump());
  ExpectFailure([&] { read(); }, "damaged");
  Write(artifact, good);
  const auto size = fs::file_size(binary);
  fs::resize_file(binary, size + 1);
  ExpectFailure([&] { read(); }, "stale");
  fs::resize_file(binary, size);

  auto reject = [&](std::size_t bytes, std::chrono::milliseconds timeout, const char* mode) {
    // Each failure must invalidate even a previously successful publication.
    Write(artifact, good);
    ExpectFailure([&] { source_fixture::Publish(artifact, bytes, timeout, binary, {mode}); });
    Require(!fs::exists(artifact), "failed producer left a publication");
    ExpectFailure([&] { read(); }, "ENOENT");
  };
  Write(fail, "");
  reject(limit, 3s, "--emit");
  fs::remove(fail);
  reject(limit, 50ms, "--slow");
  reject(1, 3s, "--emit");
}

void CheckCTest(const fs::path& binary, const fs::path& module, const fs::path& publisher) {
  const auto directory = binary.parent_path();
  const auto build = directory / "build";
  Write(directory / "CMakeLists.txt",
        "cmake_minimum_required(VERSION 3.20)\n"
        "project(FixtureContract NONE)\n"
        "enable_testing()\n"
        "set(ABCD_NODE_EXECUTABLE TRUE)\n"
        "add_executable(source_fixture_publisher IMPORTED)\n"
        "set_property(TARGET source_fixture_publisher PROPERTY IMPORTED_LOCATION [=[" +
            publisher.generic_string() + "]=])\n"
        "include([=[" + module.generic_string() + "]=])\n"
        "add_executable(emitter IMPORTED)\n"
        "set_property(TARGET emitter PROPERTY IMPORTED_LOCATION [=[" + binary.generic_string() + "]=])\n"
        "add_source_fixture(emitter 4096 3000 --emit)\n"
        "add_test(NAME consumer COMMAND emitter --consume)\n"
        "require_source_fixture(consumer emitter)\n");
  cli_fixture::RunChecked({"cmake", "-S", directory.string(), "-B", build.string()});
  const std::vector<std::string> command{
      "ctest", "--test-dir", build.string(), "-R", "^consumer$", "-j", "2", "--output-on-failure"};
  auto count = [&] { return std::stoi(cli_fixture::Read(directory / "count")); };
  for (int run = 0; run < 2; ++run) {
    const auto before = count();
    const auto output = cli_fixture::RunChecked(command);
    Require(output.find("2/2") != std::string::npos, output);
    Require(count() == before + 1, "consumer selection must run the producer exactly once");
  }
  Write(directory / "fail", "");
  const auto failed = cli_fixture::RunCombined(command);
  Require(failed.status != 0, failed.output);
  std::istringstream lines(failed.output);
  for (std::string line; std::getline(lines, line);) {
    const auto consumer = line.find("consumer");
    if (consumer != std::string::npos && line.find("Not Run", consumer) != std::string::npos) return;
  }
  throw std::runtime_error("expected skipped consumer\n" + failed.output);
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const auto self = fs::canonical(argv[0]);
    if (argc == 2) {
      const std::string mode = argv[1];
      if (mode == "--consume") {
        const auto publication = source_fixture::Publication();
        Require(!publication.empty(), "CTest did not supply the publication");
        const auto rows = source_fixture::Read(self, {"--emit"}, limit, publication);
        Require(Json::parse(rows).at("source") == source, rows);
        return 0;
      }
      if (mode == "--emit" || mode == "--scale" || mode == "--slow") return Emit(self, mode);
    }
    Require(argc == 3, "usage: generated_fixture_test <generated_fixture.cmake> <publisher>");
    const auto module = fs::canonical(argv[1]);
    const auto publisher = fs::canonical(argv[2]);
    cli_fixture::Workspace workspace;
    auto binary = fs::current_path() / "emitter";
    binary.replace_extension(self.extension());
    fs::copy_file(self, binary);
    CheckPublication(binary);
    CheckCTest(binary, module, publisher);
    std::cout << "fixture publication, freshness, limits, failure propagation and CTest selection passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
