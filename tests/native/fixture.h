// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <filesystem>
#include <string>
#include <vector>

// Shared by Linux execution tests. Each test process owns its working directory.
namespace native_fixture {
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
bool Available(const char* tool);
string Read(const std::filesystem::path& path);
void RunTo(const std::vector<string>& args, const char* output = nullptr, int expected = 0);
string Run(const std::vector<string>& args, int expected = 0);
}  // namespace native_fixture
