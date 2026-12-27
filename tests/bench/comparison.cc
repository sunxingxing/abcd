// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::string;

string Bytes(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  file.exceptions(std::ios::badbit | std::ios::failbit);
  return {std::istreambuf_iterator<char>(file), {}};
}

string Digest(const string& bytes) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned length = 0;
  Require(EVP_Digest(bytes.data(), bytes.size(), digest, &length, EVP_sha256(), nullptr) == 1 &&
          length == 32, "SHA-256");
  constexpr char digits[] = "0123456789abcdef";
  string text;
  for (unsigned i = 0; i != length; ++i) {
    text += digits[digest[i] >> 4];
    text += digits[digest[i] & 15];
  }
  return text;
}

struct Result {
  string source, diagnostics;
  std::array<size_t, 4> counts{};
  bool operator==(const Result&) const = default;
};

struct Samples {
  std::array<double, 6> wall{}, cpu{};
  void Report(const string& name) {
    std::ranges::sort(wall);
    std::ranges::sort(cpu);
    std::cout << name << " wall_ms=" << (wall[2] + wall[3]) / 2
              << " cpu_ms=" << (cpu[2] + cpu[3]) / 2
              << " range_ms=" << wall.front() << ".." << wall.back() << '\n';
  }
};

void Compare(const std::array<string, 2>& versions, string name, std::vector<fs::path> paths,
             unsigned repetitions) {
  Require(!paths.empty(), name + " missing inputs");
  std::ranges::sort(paths);
  const auto list = name + ".list";
  std::ofstream inputs(list);
  inputs.exceptions(std::ios::failbit | std::ios::badbit);
  string hashes;
  for (const auto& path : paths) {
    inputs << path.string() << '\n';
    hashes += Digest(Bytes(path)) + '\n';
  }
  inputs.close();
  std::cout << name << " inputs=" << paths.size() << " sha256=" << Digest(hashes) << '\n';
  std::array<Samples, 2> samples{};
  auto run = [&](unsigned version, int round) {
    const string prefix = name + std::to_string(version);
    const auto output = RunChecked({versions[version], list,
        round < 0 ? "1" : std::to_string(repetitions), prefix, round < 0 ? "8" : "4"});
    std::istringstream stream(output);
    Result result;
    double wall{}, cpu{};
    stream >> wall >> cpu;
    for (auto& count : result.counts) stream >> count;
    string extra;
    Require(stream && std::isfinite(wall) && std::isfinite(cpu) && wall > 0 && cpu > 0 &&
            !(stream >> extra), "invalid measurement " + output);
    result.source = Bytes(prefix + ".source");
    result.diagnostics = Bytes(prefix + ".diag");
    Require(!result.source.empty() && !result.diagnostics.empty() && result.counts[0],
            "empty recovery " + prefix);
    if (round >= 0) {
      samples[version].wall[round] = wall * 1000 / repetitions;
      samples[version].cpu[round] = cpu * 1000 / repetitions;
    }
    std::cout << prefix << " round=" << round << " " << output << std::flush;
    return result;
  };
  const std::array references{run(0, -1), run(1, -1)};
  Require(references[0].counts == references[1].counts &&
          references[0].diagnostics == references[1].diagnostics, name + " outcome changed");
  if (name == "abc")
    Require(references[0].source == references[1].source, "ABC source changed");
  // ELF readability changes are reviewed independently against the business corpus.
  for (int round = 0; round < 6; ++round)
    for (unsigned position : {0u, 1u}) {
      const unsigned version = position ^ (round & 1);
      Require(run(version, round) == references[version], name + " worker output mismatch");
    }
  for (unsigned version : {0u, 1u}) {
    std::cout << "source_sha256=" << Digest(references[version].source) << " ";
    samples[version].Report(name + std::to_string(version));
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "expected baseline candidate fixture-builder tests");
  const std::array versions{fs::absolute(argv[1]).string(), fs::absolute(argv[2]).string()};
  const auto builder = fs::absolute(argv[3]).string();
  const auto tests = fs::absolute(argv[4]);
  cli_fixture::Workspace workspace;
  for (const auto& version : versions)
    std::cout << version << " sha256=" << Digest(Bytes(version)) << '\n';
  fs::create_directory("images");
  for (const auto& app : {"ledger", "routes"})
    RunChecked({builder, "--benchmark-inputs", (tests / "native").string(), "images", app});
  std::vector<fs::path> images, fixtures;
  for (const auto& image : fs::directory_iterator("images")) images.push_back(image.path());
  Require(images.size() == 20, "incomplete application builds");
  for (const auto& dir : fs::directory_iterator(tests / "fixtures/isa")) {
    if (!dir.is_directory() || dir.path().filename().string().find("call") == string::npos) continue;
    for (const auto& file : fs::directory_iterator(dir))
      if (file.path().extension() == ".abc") fixtures.push_back(file.path());
  }
  Compare(versions, "abc", std::move(fixtures), 3);
  Compare(versions, "elf", std::move(images), 200);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
