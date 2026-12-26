// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <ratio>
#include <sstream>
#include <string>
#include <system_error>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::ordered_json;
using std::string;
using Counters = std::map<string, std::uint64_t>;

int Optimization(int argc, char** argv) {
  if (argc == 2) return 0;
  string level;
  if (argc == 4 && string(argv[2]) == "--opt-level") level = argv[3];
  if (argc == 3 && string(argv[2]).starts_with("--opt-level=")) level = string(argv[2]).substr(12);
  Require(level == "0" || level == "1",
          "usage: environment_renewal_scale_test environment_renewal_test [--opt-level 0|1]");
  return level == "1" ? 1 : 0;
}

void WriteLoop(const fs::path& source, unsigned count) {
  std::ofstream out(source, std::ios::binary);
  out << "export async function scale(keep){for(let i=0;i<3;i++){";
  for (unsigned i = 0; i < count; ++i) out << "let x" << i << " = " << i << ";";
  out << "keep(()=>[";
  for (unsigned i = 0; i < count; ++i) {
    if (i) out << ',';
    out << 'x' << i;
  }
  out << "]);}await 0;}\n";
  out.close();
  Require(out.good(), "cannot write " + source.string());
}

Counters ParseCounters(const string& output) {
  std::istringstream lines(output);
  Counters counters;
  for (string line; std::getline(lines, line);) {
    if (line.find("frame_phases=") == string::npos) continue;
    Require(counters.empty(), "multiple renewal records: " + output);
    std::istringstream fields(line);
    for (string field; fields >> field;) {
      const auto split = field.find('=');
      Require(split != string::npos && split > 0, "invalid renewal field: " + field);
      std::uint64_t value = 0;
      const auto end = field.data() + field.size();
      const auto result = std::from_chars(field.data() + split + 1, end, value);
      Require(result.ec == std::errc{} && result.ptr == end, "invalid renewal counter: " + field);
      Require(counters.emplace(field.substr(0, split), value).second, "duplicate renewal field: " + field);
    }
  }
  for (const auto* name : {"events", "transfers", "resets", "frame_phases", "flow_phases", "token_inputs"}) {
    Require(counters.contains(name), string("missing ") + name + ": " + output);
  }
  return counters;
}
}  // namespace

int main(int argc, char** argv) try {
  const int level = Optimization(argc, argv);
  fs::path compiler;
  if (const auto* path = std::getenv("ABCD_ES2ABC"); path && *path) compiler = fs::absolute(path);
  if (!fs::is_regular_file(compiler)) {
    std::cerr << "Missing SDK tool: " << compiler << '\n';
    return 77;
  }
  const auto analyzer = fs::canonical(argv[1]);
  cli_fixture::Workspace workspace;
  const auto source = fs::absolute("scale.js");
  const auto abc = fs::absolute("scale.abc");
  Json rows = Json::array();
  for (unsigned count : {100u, 200u, 201u, 400u, 800u}) {
    WriteLoop(source, count);
    fs::remove(abc);
    // Windows es2abc under WSL consumes relative paths. The native analyzer uses the absolute ABC path.
    RunChecked({compiler.string(), "--module", "--merge-abc", "--extension=js",
                "--record-name=renewal_scale", "--source-file=scale.js",
                "--output=" + fs::relative(abc).generic_string(), "--opt-level=" + std::to_string(level),
                fs::relative(source).generic_string()});
    const auto start = std::chrono::steady_clock::now();
    const auto output = RunChecked({analyzer.string(), abc.string()});
    const auto elapsed = std::chrono::steady_clock::now() - start;
    using Tick = std::chrono::duration<std::int64_t, std::ratio<1, 10000>>;
    const double seconds = static_cast<double>(std::chrono::round<Tick>(elapsed).count()) / 10000.0;
    const auto counters = ParseCounters(output);
    Require(counters.at("events") == 1, output);
    Require(counters.at("transfers") == count && counters.at("resets") == count, output);
    const auto phases = counters.at("frame_phases");
    Require(phases > 0 && phases == counters.at("flow_phases"), output);
    rows.push_back({{"cells", count}, {"frame_phases", phases},
                    {"token_inputs", counters.at("token_inputs")}, {"seconds", seconds}});
  }
  const auto baseline = rows.front().at("token_inputs").get<std::uint64_t>();
  for (const auto& row : rows) {
    Require(baseline > 0 && row.at("token_inputs") == baseline, rows.dump());
  }
  std::cout << Json{{"optimization", level}, {"cases", rows.size()}, {"rows", rows}} << '\n';
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
