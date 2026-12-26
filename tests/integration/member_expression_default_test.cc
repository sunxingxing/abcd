// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

fs::path PublishedSource(const fs::path& destination) {
  const auto manifest = Json::parse(Read(destination / "manifest.json"));
  const Json* selected = nullptr;
  for (const auto& record : manifest.at("records")) {
    const auto status = record.find("source_status");
    if (status == record.end() || (*status != 0 && *status != 3)) continue;
    Require(!selected, "multiple published records: " + manifest.dump());
    selected = &record;
  }
  Require(selected != nullptr, "no published record: " + manifest.dump());
  Require(selected->at("source_complete") == true && selected->at("source_status") == 0,
          "incomplete source: " + selected->dump());
  return destination / selected->at("source").get<string>();
}

void CheckSource(std::string_view text) {
  constexpr std::string_view marker = "constructor(";
  const auto start = text.find(marker);
  Require(start != text.npos, "missing constructor");
  const auto parameters = text.substr(start + marker.size());
  const auto signature = parameters.substr(0, parameters.find(')'));
  Require(std::count(signature.begin(), signature.end(), '=') == 6,
          "expected six defaults: " + string(signature));
  Require(signature.find("Mode.Normal") != signature.npos &&
              signature.find("globalThis.Alignment.Center") != signature.npos,
          "missing member defaults: " + string(signature));
  Require(text.find("static") != text.npos && text.find("new C(1)") != text.npos,
          "missing static instance initializer");
}

void Write(const fs::path& path, std::string_view text) {
  std::ofstream file(path, std::ios::binary);
  file << text;
  file.close();
  Require(file.good(), "cannot write " + path.string());
}

Json Trace(const string& node, const fs::path& folder, string program) {
  fs::create_directory(folder);
  for (const string from : {"'./mode.js'", "\"./mode.js\""}) {
    const string to = from.front() + string("./mode.mjs") + from.back();
    for (auto pos = program.find(from); pos != string::npos; pos = program.find(from, pos + to.size()))
      program.replace(pos, from.size(), to);
  }
  Write(folder / "input.mjs", program);
  Write(folder / "mode.mjs", "export const Mode = globalThis.Mode;\n");
  Write(folder / "run.mjs", R"js(
const log = [];
globalThis.Mode = {get Normal() { log.push('Normal'); return 2; }};
globalThis.Alignment = {get Center() { log.push('Center'); return 3; }};
const {C} = await import('./input.mjs');
const result = [C.length, C.instance instanceof C, Object.values(C.instance),
                Object.values(new C(9)), Object.values(new C(8, null, 0, 0, -1, 1, 0))];
console.log(JSON.stringify({result, log}));
)js");
  const auto trace = Json::parse(RunChecked({node, (folder / "run.mjs").string()}));
  const auto& result = trace.at("result");
  Require(result.at(0) == 1 && result.at(1) == true,
          folder.string() + ": wrong constructor length or instance: " + trace.dump());
  return trace;
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 7, "usage: member_expression_default_test engine probe fixture output oracle node");
  const auto engine = fs::absolute(argv[1]).string();
  const auto probe = fs::absolute(argv[2]).string();
  const auto fixture = fs::absolute(argv[3]).string();
  const auto output = fs::absolute(argv[4]);
  const auto oracle = fs::absolute(argv[5]);
  const fs::path runtime = argv[6];
  const auto node = runtime.has_parent_path() ? fs::absolute(runtime).string() : runtime.string();

  fs::create_directories(output);
  fs::current_path(output);
  cli_fixture::Workspace workspace;
  const auto destination = fs::current_path() / "export";
  RunChecked({engine, fixture, destination.string(), "--workers", "8", "--value-source",
              "--language-source"});
  const auto source = PublishedSource(destination);
  cli_fixture::RunTo({node, "--check", source.string()});
  const auto text = Read(source);
  CheckSource(text);
  const auto original = Trace(node, "original", Read(oracle));
  const auto emitted = Trace(node, "emitted", text);
  Require(original == emitted, "trace mismatch: " + original.dump() + " vs " + emitted.dump());
  cli_fixture::RunTo({probe, fixture, "461"});
  std::cout << "guarded import/property defaults publish with declared member length 1\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
