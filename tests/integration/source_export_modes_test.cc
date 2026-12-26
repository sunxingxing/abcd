// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

constexpr char kRequest[] = "@normalized:N&&&@scope/sdk/Index&1.2";

void ConfigureExport() {
#ifdef _WIN32
  Require(_wputenv_s(L"ABCD_DEBUG_ARTIFACTS", L"") == 0, "unset ABCD_DEBUG_ARTIFACTS");
  Require(_wputenv_s(L"ABCD_CACHE_DIR", L"off") == 0, "disable record cache");
#else
  Require(unsetenv("ABCD_DEBUG_ARTIFACTS") == 0, "unset ABCD_DEBUG_ARTIFACTS");
  Require(setenv("ABCD_CACHE_DIR", "off", 1) == 0, "disable record cache");
#endif
}

void Compile(const string& compiler, const string& record, const string& source, bool optimize = false) {
  std::ofstream file("sample.js", std::ios::binary);
  file << source;
  file.close();
  Require(file.good(), "cannot write sample.js");
  // Windows SDK tools under WSL share the workspace but cannot use its Linux absolute paths.
  std::vector<string> args{compiler, "--module", "--merge-abc", "--record-name=" + record};
  if (optimize) args.push_back("--opt-level=2");
  args.insert(args.end(), {"--output=sample.abc", "sample.js"});
  RunChecked(args);
}

Json Export(const string& engine, const string& output, bool debug = false) {
  std::vector<string> args{engine, "decompile", "sample.abc", "-o", output};
  if (debug) args.push_back("--debug-artifacts");
  args.insert(args.end(), {"--workers", "8", "--performance-summary"});
  auto result = Json::parse(RunChecked(args));
  Require(result.at("performance").at("phases").at("print").at("calls") == 1, result.dump());
  return result;
}

void CheckDebug(const string& rendered) {
  const fs::path debug = "debug";
  const auto manifest = Json::parse(Read(debug / "manifest.json"));
  const auto& records = manifest.at("records");
  const Json* complete = nullptr;
  for (const auto& row : records) {
    if (!row.value("source_complete", false)) continue;
    Require(!complete, "multiple complete sources");
    complete = &row;
  }
  Require(complete != nullptr, "missing complete source");
  auto artifact = [&](const char* key) { return debug / complete->at(key).get<string>(); };
  Require(rendered == Read(artifact("source")), "debug and release sources differ");
  const auto metadata = Json::parse(Read(artifact("metadata")));
  const auto& requests = metadata.at("module").at("requests");
  Require(std::find(requests.begin(), requests.end(), Json(kRequest)) != requests.end(), requests.dump());
  Require(Read(artifact("declarations")).find(R"(from "@scope/sdk/Index")") != string::npos,
          "missing normalized import in declarations");
  for (const auto* key : {"entry_positions", "method_positions"}) {
    const fs::path name = complete->at(key).get<string>();
    Require(!name.empty() && *name.begin() == "positions", name.string());
    const auto report = Json::parse(Read(debug / name));
    const auto& positions = report.at("positions");
    Require(!positions.empty(), name.string());
    for (const auto& span : positions) {
      const auto& begin = span.at("begin").at(0);
      const auto& end = span.at("end").at(0);
      Require(begin.is_number_integer() && end.is_number_integer() && begin >= 0 && begin <= end &&
                  end <= rendered.size(), span.dump());
    }
  }
  for (const auto& entry : fs::recursive_directory_iterator(debug / "sources")) {
    Require(!entry.path().filename().string().ends_with(".json"), entry.path().string());
  }
}

void CheckModes(const string& engine, const string& compiler) {
  Compile(compiler, "sample", R"js(
import { alpha } from "@normalized:N&&&@scope/sdk/Index&1.2";
import "@normalized:Y&&&libreader.so&";
import "@normalized:N&&&@scope/dual/api&1";
import "@normalized:N&&&@scope/dual/api&2";
import "@normalized:N&feature&bundle&@scope/remote/api&1";
export { alpha };
export * from "@normalized:N&&&@scope/other/api&3";
export const wire = "@normalized:N&&&@scope/sdk/Index&1.2";
export function load() { return import("@normalized:N&&&@scope/sdk/Index&1.2"); }
export function choose(specifier) { return import(specifier); }
)js");
  for (bool debug : {false, true}) {
    const auto report = Export(engine, debug ? "debug" : "release", debug);
    const auto& counts = report.at("counts");
    std::size_t selected = 0;
    if (debug) {
      selected = counts.at("records").get<std::size_t>();
    } else {
      for (const auto& count : counts) selected += count.get<std::size_t>();
    }
    Require(report.at("performance").at("workers") == std::min<std::size_t>(8, selected), report.dump());
  }
  std::vector<fs::path> files;
  for (const auto& entry : fs::recursive_directory_iterator("release")) {
    if (entry.is_regular_file()) files.push_back(entry.path());
  }
  Require(files.size() == 1 && files.front().extension() == ".mjs", "expected one release .mjs file");
  const auto rendered = Read(files.front());
  for (const auto* fragment : {R"(from "@scope/sdk/Index")", R"(import "libreader.so")",
                               R"(export * from "@scope/other/api")", R"js(import("@scope/sdk/Index"))js",
                               R"(import "@normalized:N&&&@scope/dual/api&1")",
                               R"(import "@normalized:N&&&@scope/dual/api&2")",
                               R"(import "@normalized:N&feature&bundle&@scope/remote/api&1")"}) {
    Require(rendered.find(fragment) != string::npos, fragment);
  }
  // Only the ordinary string value retains the original request.
  const auto first = rendered.find(kRequest);
  Require(first != string::npos && rendered.find(kRequest, first + 1) == string::npos, rendered);
  CheckDebug(rendered);
}

void CheckLarge(const string& engine, const string& compiler) {
  for (std::size_t size : {70 * 1024, 1024 * 1024 + 256}) {
    const string value(size, 'x');
    Compile(compiler, "large", "export const longValue = \"" + value + "\";\n");
    const string output = "large-" + std::to_string(size);
    const auto report = Export(engine, output);
    Require(report.at("counts").at("written") == 1, report.dump());
    Require(Read(fs::path(output) / "large.mjs").find(value) != string::npos, output + ": truncated literal");
  }
}

bool IsField(const string& name) {
  return name == "arg0" || name == "binding0" || name == "local1";
}

void CheckNames(const string& engine, const string& compiler) {
  Compile(compiler, "names", R"js(
export const $price = "$arg0";
export class Counter {
  constructor() { this.arg0 = 1; this.binding0 = 2; this.local1 = 3; }
  read(input) { return input + this.arg0 + this.binding0; }
  add(input) { return input + 1; }
  capture(input) { return () => input + 1; }
}
)js", true);
  RunChecked({engine, "d", "sample.abc", "-o", "names", "-j", "8", "--require-complete"});
  const auto text = Read("names/names.mjs");
  Require(text.find(R"(let $price = "$arg0";)") != string::npos, text);
  Require(text.find("this.arg0") != string::npos && text.find("this.binding0") != string::npos, text);
  for (const string method : {"read", "add", "capture"}) {
    std::smatch parameter;
    Require(std::regex_search(text, parameter, std::regex("\\b" + method + R"(\((\w+)\))")) &&
                !IsField(parameter[1].str()), text);
  }
  std::smatch captured;
  Require(std::regex_search(text, captured, std::regex(R"(capture\((\w+)\) \{\s+let (\w+) = \1;)")), text);
  const auto local = captured[2].str();
  Require(!IsField(local) && local != captured[1].str(), text);
  Require(text.find("return " + local + " + 1;") != string::npos, text);
  Require(!std::regex_search(text, std::regex(R"(\$(?:local|value|phi|binding)\d+|\bphi\d+\b)")), text);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: source_export_modes_test engine compiler");
  const auto engine = fs::absolute(argv[1]).string();
  if (!fs::is_regular_file(argv[2])) {
    std::cerr << "Missing SDK compiler: " << argv[2] << '\n';
    return 77;
  }
  const auto compiler = fs::absolute(argv[2]).string();
  cli_fixture::Workspace workspace;
  ConfigureExport();
  CheckModes(engine, compiler);
  CheckLarge(engine, compiler);
  CheckNames(engine, compiler);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
