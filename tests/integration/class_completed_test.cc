// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <filesystem>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

Json SourceRecord(const fs::path& destination) {
  const auto manifest = Json::parse(cli_fixture::Read(destination / "manifest.json"));
  const Json* selected = nullptr;
  for (const auto& record : manifest.at("records")) {
    const auto status = record.find("source_status");
    if (status == record.end() || (*status != 0 && *status != 3)) continue;
    Require(!selected, "multiple source records in " + destination.string());
    selected = &record;
  }
  Require(selected != nullptr, "missing source record in " + destination.string());
  return *selected;
}

void CheckEarlyExposure(const string& label, const Json& record) {
  Require(record.at("source_complete") == false && record.at("executable") == false,
          label + ": early exposure published: " + record.dump());
  const auto& failure = record.at("source_failure");
  const auto causes = Json::array({
      {{"domain", "abcd::source::ClassSelfError"}, {"value", 5}},
      {{"domain", "abcd::source::ClassSelfInitializationError"}, {"value", 13}}});
  Require(failure.at("causes") == causes, label + ": wrong failure causes: " + failure.dump());
  const auto& recovery = failure.at("class_self_initialization").at("recovery");
  Require(recovery.at("kind") == 13 && recovery.at("projection") == 4,
          label + ": wrong early exposure recovery: " + recovery.dump());
  std::cout << label << " typed recovery gate " << recovery.at("projection") << std::endl;
}

string Observe(const string& node, const fs::path& source) {
  constexpr auto runner = R"js(
import {pathToFileURL} from 'node:url';
globalThis.log = [];
try {
  const {s} = await import(pathToFileURL(process.argv[1]));
  console.log(JSON.stringify({name:s.constructor.name,
    same:s === s.constructor.getInstance(), log:globalThis.log}));
} catch(e) { console.log(JSON.stringify({error:e.constructor.name, log:globalThis.log})); }
)js";
  return RunChecked({node, "--input-type=module", "-e", runner, source.string()});
}

void CheckPublished(const string& node, const string& label, const fs::path& original,
                    const fs::path& printed, bool throws) {
  cli_fixture::RunTo({node, "--check", printed.string()});
  const auto before = Observe(node, original);
  const auto after = Observe(node, printed);
  Require(before == after, label + ": stdout mismatch\noriginal: " + before + "\nemitted: " + after);
  const Json expected = throws
      ? Json{{"error", "RangeError"}, {"log", Json::array({"get"})}}
      : Json{{"name", "S"}, {"same", true}, {"log", Json::array()}};
  Require(Json::parse(before) == expected, label + ": unexpected runtime observation: " + before);
  std::cout << label << " published; node --check and engine-output differential" << std::endl;
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: class_completed_test engine fixtures output node");
  const auto engine = fs::absolute(argv[1]).string();
  const auto fixtures = fs::canonical(argv[2]);
  const auto output = fs::absolute(argv[3]);
  const fs::path runtime = argv[4];
  const auto node = runtime.has_parent_path() ? fs::absolute(runtime).string() : runtime.string();
  fs::create_directories(output);
  fs::current_path(output);
  cli_fixture::Workspace workspace;
  const auto scratch = fs::current_path();
  for (const string name : {"completed", "completed_throw", "completed_self", "completed_early"}) {
    const auto original = scratch / (name + ".mjs");
    if (name != "completed_early") fs::copy_file(fixtures / (name + ".js"), original);
    for (const auto* suffix : {"", "-O1"}) {
      const auto label = name + suffix;
      const auto destination = scratch / label;
      RunChecked({engine, (fixtures / (label + ".abc")).string(), destination.string(),
                  "--workers", "8", "--value-source", "--language-source"});
      const auto record = SourceRecord(destination);
      if (name == "completed_early") {
        CheckEarlyExposure(label, record);
        continue;
      }
      Require(record.at("source_complete") == true && record.at("source_status") == 0,
              label + ": incomplete source: " + record.dump());
      CheckPublished(node, label, original, destination / record.at("source").get<string>(),
                     name == "completed_throw");
    }
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
