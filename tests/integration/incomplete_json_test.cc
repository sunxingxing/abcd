// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include <algorithm>
#include <fstream>
#include <limits>
#include <sstream>
#include <nlohmann/json.hpp>
#include <zlib.h>

using namespace cli_fixture;
namespace fs = std::filesystem;
using Json = nlohmann::json;

int main(int argc, char** argv) {
  Require(argc == 3, "expected CLI and ABC paths");
  Workspace workspace;
  auto bytes = Read(argv[2]);
  // Replace A.f's seven-byte body with five NOPs, LDHOLE, RETURN.
  // Returning an internal value omits this member but preserves the class.
  const string guard("\x60\x04\xc9\x00\x02\x03\x65", 7);
  const auto pos = bytes.find(guard);
  Require(pos != string::npos && bytes.find(guard, pos + 1) == string::npos && pos >= 12, "A.f body");
  bytes.replace(pos, guard.size(), "\xd5\xd5\xd5\xd5\xd5\x70\x64", 7);
  Require(bytes.size() - 12 <= std::numeric_limits<uInt>::max(), "ABC too large");
  const auto checksum = adler32(1, reinterpret_cast<const Bytef*>(bytes.data() + 12),
                                static_cast<uInt>(bytes.size() - 12));
  for (unsigned i = 0; i < 4; ++i) bytes[8 + i] = static_cast<char>((checksum >> (8 * i)) & 255);
  std::ofstream("partial.abc", std::ios::binary) << bytes;
  const auto debug = RunSeparate({argv[1], "d", "partial.abc", "--json", "-o", "debug", "--debug-artifacts"});
  Require(debug.status == 0, debug.error);
  const auto manifest = Json::parse(Read("debug/manifest.json"));
  const auto& rows = manifest.at("records");
  const auto incomplete = [](const Json& row) { return row.value("source_status", -1) == 4; };
  Require(std::count_if(rows.begin(), rows.end(), incomplete) == 1, manifest.dump());
  const auto& expected = *std::find_if(rows.begin(), rows.end(), incomplete);
  Require(expected.at("source_omitted_members").size() == 1, expected.dump());
  const auto diagnostics = [&](const string& errors, const fs::path& output) {
    std::istringstream input(errors);
    unsigned count = 0;
    for (string line; std::getline(input, line);) {
      if (!line.starts_with('{')) continue;
      const auto row = Json::parse(line);
      if (!incomplete(row)) continue;
      ++count;
      for (auto key : {"entity", "source_complete", "source_omitted_members"})
        Require(row.at(key) == expected.at(key), row.dump());
      Require(row.at("incomplete_source") == row.at("planned_source"), row.dump());
      Require(fs::is_regular_file(output / row.at("incomplete_source").get<string>()), row.dump());
    }
    return count;
  };
  Require(diagnostics(debug.error, "debug") == 0, debug.error);
  for (bool strict : {false, true}) {
    const string output = strict ? "strict" : "plain";
    std::vector<string> args{argv[1], "d", "partial.abc", "--json", "-o", output, "--workers", "4"};
    if (strict) args.emplace_back("--require-complete");
    const auto run = RunSeparate(args);
    Require(run.status == (strict ? 3 : 0), run.error);
    const auto summary = Json::parse(run.output);
    Require(summary.at("recovery").at("incomplete") == 1 && !fs::exists(output + "/manifest.json"), run.output);
    Require(diagnostics(run.error, output) == 1, run.error);
  }
}
