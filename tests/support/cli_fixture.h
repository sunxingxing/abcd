// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

// Each test process owns its working directory.
namespace cli_fixture {
using std::string;

class Workspace {
 public:
  Workspace();
  ~Workspace();
  Workspace(const Workspace&) = delete;
  Workspace& operator=(const Workspace&) = delete;

 private:
  std::filesystem::path base_, root_;
};

void Require(bool ok, const string& message);
#ifndef _WIN32
bool Available(const char* tool);
#endif
struct Result {
  int status;
  string output;
};
Result Run(const std::vector<string>& args);
struct SeparateResult {
  int status;
  string output;
  string error;
};
// Capture stdout and stderr independently in the test workspace.
SeparateResult RunSeparate(const std::vector<string>& args);
// UTF-8 arguments. Concurrent callers must supply distinct workspace prefixes.
SeparateResult RunSeparate(const std::vector<string>& args, const std::filesystem::path& capture_prefix);
// Capture both streams from the child without redirecting the test process.
Result RunCombined(const std::vector<string>& args);
Result RunCombined(const std::vector<string>& args, std::chrono::milliseconds timeout);
string Read(const std::filesystem::path& path);
void RunTo(const std::vector<string>& args, const char* output = nullptr, int expected = 0);
string RunChecked(const std::vector<string>& args, int expected = 0);
string RunChecked(const std::vector<string>& args, std::chrono::milliseconds timeout);
}  // namespace cli_fixture
