// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <stdexcept>
#include <zlib.h>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

void Write(const string& path, const string& data) {
  std::ofstream file(path, std::ios::binary);
  file.write(data.data(), data.size());
  file.close();
  Require(file.good(), path);
}

// The independent Chain fixture contains just two integer TYPE_REF tags,
// one in each placement. Check the mutated metadata independently below.
string MixedFields(string bytes) {
  const string tag("\x02\x08\0\0\0", 5);
  unsigned changed = 0;
  for (auto i = bytes.find(tag); i != string::npos; i = bytes.find(tag, i + tag.size())) {
    bytes[i + 1] = static_cast<char>(changed++ == 0 ? 168 : 40);
  }
  Require(changed == 2 && bytes.size() >= 12, "unexpected Chain metadata");
  const auto checksum = adler32_z(1, reinterpret_cast<const Bytef*>(bytes.data() + 12), bytes.size() - 12);
  for (unsigned i = 0; i < 4; ++i) bytes[8 + i] = static_cast<char>(checksum >> (8 * i));
  return bytes;
}

string Recover(const string& tool, const string& abc, const string& out) {
  RunChecked({tool, abc, out, "--debug-artifacts", "--workers", "1"});
  const auto manifest = Json::parse(Read(out + "/manifest.json"));
  for (const auto& record : manifest.at("records")) {
    if (record.at("source_status") == 2) continue;
    Require(record.at("source_complete") == true && record.at("source_language") == "arkts", record.dump());
    return Read(std::filesystem::path(out) / record.at("source").get<string>());
  }
  throw std::runtime_error("missing Sendable record");
}
}  // namespace

int main(int argc, char** argv) {
  Require(argc == 4 || argc == 5, "expected exporter, metadata probe and Chain fixture, optionally es2abc");
  cli_fixture::Workspace workspace;
  const auto metadata = [&](const string& abc) { return Json::parse(RunChecked({argv[2], abc})); };
  Write("union.abc", MixedFields(Read(argv[3])));
  const auto chain = metadata("union.abc");
  const auto& fields = chain.at(0).at("classes").at(0).at("fields");
  Require(fields.at(0).at("mask") == 168 && fields.at(0).at("placement") == 0 &&
      fields.at(2).at("mask") == 40 && fields.at(2).at("placement") == 1, fields.dump());
  const auto text = Recover(argv[1], "union.abc", "chain");
  Require(text.find("tail: ArkStorage0.Generic | ESObject | undefined;") != string::npos &&
      text.find("static head: ArkStorage0.Generic | ESObject;") != string::npos &&
      text.find("weight: number;") != string::npos, text);
  if (argc == 4) return 0;

  Write("mixed.ts", R"(declare namespace Model { type Stored = unknown; }
export class Slots {
  static value: Model.Stored | Slots;
  constructor() { "use sendable"; }
}
)");
  for (const auto level : {0, 2}) {
    const auto compile = [&](const string& input, const string& output, const string& record) {
      RunChecked({argv[4], "--module", "--merge-abc", "--extension=ts", "--opt-level=" + std::to_string(level),
                  "--record-name=" + record, "--output=" + output, input});
    };
    compile("mixed.ts", "mixed.abc", "mixed-static");
    const auto expected = metadata("mixed.abc");
    Require(expected.at(0).at("classes").at(0).at("fields").at(0).at("mask") == 40, expected.dump());
    Write("static.ets", Recover(argv[1], "mixed.abc", "static" + std::to_string(level)));
    compile("static.ets", "static.abc", "mixed-static");
    Require(metadata("static.abc") == expected, "static field mask or class changed");
    Write("chain.ets", text);
    compile("chain.ets", "rebuilt.abc", "chain");
    Require(metadata("rebuilt.abc") == chain, "instance or static union changed");
  }
}
