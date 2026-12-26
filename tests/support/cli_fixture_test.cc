// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <string_view>

int main(int argc, char** argv) try {
  using cli_fixture::Require;
  if (argc == 2 && std::string_view(argv[1]) == "emit") {
    std::fputs("child", stdout);
    return 0;
  }
  const auto self = std::filesystem::absolute(argv[0]).string();
  if (argc == 2 && std::string_view(argv[1]) == "capture") {
    // Give the parent a pending write when each child redirects its output.
    static char buffer[BUFSIZ];
    Require(std::setvbuf(stdout, buffer, _IOFBF, sizeof(buffer)) == 0, "stdout buffering");
    std::fputs("pending", stdout);
    const std::vector<std::string> command{self, "emit"};
    Require(cli_fixture::RunChecked(command) == "child", "stdout capture");
    const auto combined = cli_fixture::RunCombined(command);
    Require(!combined.status && combined.output == "child", "combined capture");
    const auto separate = cli_fixture::RunSeparate(command);
    Require(!separate.status && separate.output == "child" && separate.error.empty(), "separate capture");
    return 0;
  }
  Require(argc == 1, "invalid arguments");
  cli_fixture::Workspace workspace;
  const auto outer = cli_fixture::RunSeparate({self, "capture"}, "outer");
  Require(!outer.status && outer.error.empty(), outer.error);
  Require(outer.output == "pending", "inherited output flushed by child: " + outer.output);
  return 0;
} catch (const std::exception& error) {
  std::fprintf(stderr, "%s\n", error.what());
  return 1;
}
