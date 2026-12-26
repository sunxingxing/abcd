// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "fixture_replay.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <set>
#include <sstream>
#include <exception>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using cli_fixture::Read;
using isa_oracle::FileDigest;
using isa_oracle::Json;
using std::string;

void CheckInstructions(const fs::path& probe, const fs::path& abc, const Json& opcodes) {
  std::istringstream rows(RunChecked({probe.string(), abc.string()}));
  std::set<int> seen;
  for (string line; std::getline(rows, line);) {
    const auto row = Json::parse(line);
    if (row.at("type") == "instruction") seen.insert(row.at("encoding").at("opcode").get<int>());
  }
  for (const auto& opcode : opcodes) {
    Require(seen.contains(opcode.get<int>()), abc.string() + ": missing opcode " + opcode.dump());
  }
}

void CheckScript(const fs::path& engine, const fs::path& abc, const string& kind) {
  const auto out = fs::absolute(abc.stem());
  RunChecked({engine.string(), abc.string(), out.string(), "--value-source", "--language-source",
              "--debug-artifacts"});
  const auto records = Json::parse(Read(out / "manifest.json")).at("records");
  bool found = false;
  for (const auto& record : records) {
    if (!found && record.value("source_language", "") == "javascript-script") {
      const bool supported = kind == "sloppy" || kind == "script" || kind == "wide";
      Require(record.at("source_status") == (supported ? 0 : 3), record.dump());
      found = true;
    } else {
      Require(record.at("source_status") == 2, record.dump());
    }
  }
  Require(found, abc.string() + ": missing script");
}
}  // namespace

int main(int argc, char** argv) try {
  const bool sdk_only = argc == 6 && string(argv[5]) == "--sdk-only";
  Require(argc == 5 || sdk_only, "usage: engine probe source_root node [--sdk-only]");
  const auto engine = fs::canonical(argv[1]);
  const auto probe = fs::canonical(argv[2]);
  const fs::path directory = "tests/fixtures/isa/globals";
  const auto fixtures = fs::canonical(argv[3]) / directory;
  const auto node = fs::canonical(argv[4]);
  fs::path compiler = "/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/"
                      "ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc";
  if (const auto* path = std::getenv("ABCD_ES2ABC"); path && *path) compiler = fs::absolute(path);
  cli_fixture::Workspace workspace;
  // These standard script observations run even if SDK replay is unavailable.
  const auto observed = Json::parse(RunChecked({node.string(), "-e",
      "const vm=require('node:vm'),fs=require('node:fs'),a={},b={};"
      "vm.runInNewContext(fs.readFileSync(process.argv[1],'utf8'),a);"
      "vm.runInNewContext(fs.readFileSync(process.argv[2],'utf8'),b);"
      "console.log(JSON.stringify([a.observation,b.missing]));",
      (fixtures / "tdz.js").string(), (fixtures / "sloppy.js").string()}));
  Require(observed == Json::array({"ReferenceError", 4}), observed.dump());
  if (sdk_only && !fs::is_regular_file(compiler)) {
    std::cerr << "Missing SDK tool: " << compiler << '\n';
    return 77;
  }
  const auto registry = Json::parse(Read(fixtures / "manifest.json"));
  std::set<string> pending;
  for (const string kind : {"const", "script", "sloppy", "tdz", "wide"}) {
    for (const auto* level : {"default", "o0", "o1"}) pending.insert(kind + "-" + level + ".abc");
  }
  for (const auto& entry : registry.at("fixtures")) {
    const auto abc = fixtures / entry.at("path").get<string>();
    const auto source = fixtures / entry.at("source").get<string>();
    Require(pending.erase(abc.filename().string()) == 1, abc.string());
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), abc.string());
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    const auto& args = entry.at("command");
    Require(std::find(args.begin(), args.end(), "--module") == args.end(), args.dump());
    if (sdk_only) {
      isa_oracle::ReplayFixture(compiler, entry, source, directory, fs::absolute(abc.filename()));
      continue;
    }
    CheckScript(engine, abc, source.stem().string());
    CheckInstructions(probe, abc, entry.at("opcodes"));
  }
  Require(pending.empty(), "missing historical script fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
