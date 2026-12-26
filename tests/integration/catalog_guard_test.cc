// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using std::string;
using std::string_view;

struct Guard {
  string_view original;
  string_view replacement;
  const char* output;
  string_view diagnostic;
};

constexpr Guard isa{"title: constant object loaders", "title: unclassified fixture",
                    "catalog.inc", "unclassified ISA groups: unclassified fixture"};
constexpr Guard access_catalog{"sig: ldundefined", "sig: ldunclassifiedfixture",
                               "access.inc", "unclassified access mnemonic ldunclassifiedfixture"};

void CheckGuard(const Guard& guard, const string& ruby, const fs::path& root,
                const fs::path& catalog_template) {
  auto yaml = cli_fixture::Read(root / "isa.yaml");
  auto pos = yaml.find(guard.original);
  Require(pos != string::npos, "missing ISA fixture input: " + string(guard.original));
  do {
    yaml.replace(pos, guard.original.size(), guard.replacement);
    pos = yaml.find(guard.original, pos + guard.replacement.size());
  } while (pos != string::npos);

  cli_fixture::Workspace workspace;
  const auto fixture = fs::current_path() / "isa.yaml";
  std::ofstream file(fixture, std::ios::binary);
  file << yaml;
  file.close();
  Require(file.good(), "failed to write modified ISA fixture");

  const auto result = cli_fixture::RunCombined(
      {ruby, (root / "gen.rb").string(), "-d", fixture.string(), "-r",
       (root / "isapi.rb").string(), "-t", catalog_template.string(), "-o",
       (fs::current_path() / guard.output).string()});
  Require(result.status != 0 && result.output.find(guard.diagnostic) != string::npos,
          "expected rejection with '" + string(guard.diagnostic) + "', got status " +
              std::to_string(result.status) + "\n" + result.output);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: catalog_guard_test isa|access ruby isa_root template");
  const string_view mode = argv[1];
  Require(mode == "isa" || mode == "access", "unknown catalog: " + string(mode));
  const fs::path ruby = argv[2];
  CheckGuard(mode == "isa" ? isa : access_catalog,
             ruby.has_parent_path() ? fs::absolute(ruby).string() : ruby.string(),
             fs::absolute(argv[3]), fs::absolute(argv[4]));
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
