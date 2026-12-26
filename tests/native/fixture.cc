// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "fixture.h"

#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>

namespace native_fixture {
namespace fs = std::filesystem;

Workspace::Workspace() : base_(fs::current_path()) {
  char name[] = "native-test-XXXXXX";
  Require(mkdtemp(name) != nullptr, "temporary directory");
  root_ = base_ / name;
  fs::current_path(root_);
}

Workspace::~Workspace() {
  std::error_code error;
  fs::current_path(base_, error);
  if (!error) fs::remove_all(root_, error);
  if (error) std::fprintf(stderr, "Cleanup failed for %s\n", root_.c_str());
}

bool Available(const char* tool) {
  std::istringstream paths(std::getenv("PATH") ? std::getenv("PATH") : "");
  for (string dir; std::getline(paths, dir, ':');) {
    const auto file = fs::path(dir) / tool;
    std::error_code error;
    if (fs::is_regular_file(file, error) && access(file.c_str(), X_OK) == 0) return true;
  }
  return false;
}

void Require(bool ok, const string& message) {
  if (!ok) throw std::runtime_error(message);
}

string Read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  Require(input.good(), path.string());
  return {std::istreambuf_iterator<char>(input), {}};
}

void RunTo(const std::vector<string>& args, const char* output, int expected) {
  Require(!args.empty(), "empty command");
  std::vector<char*> command;
  for (const auto& arg : args) command.push_back(const_cast<char*>(arg.c_str()));
  command.push_back(nullptr);
  const auto child = fork();
  Require(child >= 0, "fork failed");
  if (!child) {
    if (output && !std::freopen(output, "wb", stdout)) _exit(126);
    execvp(command.front(), command.data());
    _exit(errno == ENOENT ? 127 : 126);
  }
  int status;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) throw std::runtime_error("waitpid failed");
  Require(WIFEXITED(status) && WEXITSTATUS(status) == expected,
          args.front() + " unexpected process status " + std::to_string(status));
}

string Run(const std::vector<string>& args, int expected) {
  RunTo(args, "command.stdout", expected);
  return Read("command.stdout");
}
}  // namespace native_fixture
