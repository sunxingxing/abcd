// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <string>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::string;

void Write(const fs::path& path, const string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

string Source(int count) {
  string text = "export function scale() { return {\n";
  for (int i = 0; i < count; ++i) {
    if (i) text += ",\n";
    const auto index = std::to_string(i);
    text += "get p" + index + "() { return " + index + "; }, set p" + index + "(v) {}";
  }
  return text + "\n}; }\n";
}

using Measurements = std::map<string, unsigned long long>;

Measurements Parse(const string& output) {
  static const std::regex counter(R"(\b(retained_nodes|order_checks)=(\d+))");
  Measurements values;
  for (std::sregex_iterator it(output.begin(), output.end(), counter), end; it != end; ++it) {
    values[it->str(1)] = std::stoull(it->str(2));
  }
  Require(!values.empty(), "missing measurements: " + output);
  for (const auto& [key, value] : values) Require(value != 0, key + " is zero: " + output);
  return values;
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: object_creation_context_scale_test executable compiler");
  const auto executable = fs::canonical(argv[1]);
  const auto compiler = fs::canonical(argv[2]);
  cli_fixture::Workspace workspace;
  Measurements previous;
  for (int count : {200, 201, 400, 800}) {
    Write("source.js", Source(count));
    RunChecked({compiler.string(), "--module", "--merge-abc", "--extension=js",
                "--record-name=context_scale", "--source-file=source.js", "--output=source.abc", "source.js"});
    const auto output = RunChecked({executable.string(), fs::absolute("source.abc").string(), std::to_string(count)});
    std::cout << output << std::flush;
    auto current = Parse(output);
    if (!previous.empty()) {
      Require(current.size() == previous.size(), "counter set changed: " + output);
      for (const auto& [key, value] : current) {
        Require(previous.contains(key), "unexpected counter: " + key);
        const auto prior = previous.at(key);
        // Integer division keeps the strict threefold bound without overflowing.
        Require(key == "order_checks" ? value == prior : value / 3 < prior,
                key + " previous=" + std::to_string(prior) + " current=" + std::to_string(value));
      }
    }
    previous.swap(current);
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
