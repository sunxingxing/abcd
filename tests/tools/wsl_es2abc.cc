// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// Preserve the test's working directory and argument boundaries across WSL.
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using std::string;

int Invoke(std::vector<string> args, string* output) {
  std::vector<char*> command;
  for (auto& arg : args) command.push_back(arg.data());
  command.push_back(nullptr);
  auto run = [&] {
    execvp(command.front(), command.data());
    _exit(errno == ENOENT ? 127 : 126);
  };
  if (!output) run();
  int channel[2];
  if (pipe(channel)) return 126;
  const auto child = fork();
  if (!child) {
    close(channel[0]);
    if (dup2(channel[1], STDOUT_FILENO) < 0) _exit(126);
    close(channel[1]);
    run();
  }
  close(channel[1]);
  bool error = false;
  char buffer[8192];
  for (;;) {
    const auto size = read(channel[0], buffer, sizeof(buffer));
    if (size < 0 && errno == EINTR) continue;
    if (size <= 0) {
      error = size < 0;
      break;
    }
    output->append(buffer, static_cast<std::size_t>(size));
  }
  close(channel[0]);
  if (child < 0) return 126;
  int status;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) return 126;
  if (error) return 126;
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
}  // namespace

int main(int argc, char** argv) {
  std::vector<string> args{ABCD_WINDOWS_COMPILER};
  bool assembly = false;
  for (int i = 1; i < argc; ++i) {
    const string arg = argv[i];
    assembly |= arg == "--dump-assembly";
    const string prefix = arg.starts_with("--output=") ? "--output=" : "";
    const auto path = arg.substr(prefix.size());
    if (!path.starts_with('/')) {
      args.push_back(arg);
      continue;
    }
    string translated;
    if (int status = Invoke({"wslpath", "-w", path}, &translated)) return status;
    if (translated.ends_with('\n')) translated.pop_back();
    args.push_back(prefix + translated);
  }
  string output;
  const int status = Invoke(std::move(args), assembly ? &output : nullptr);
  for (std::size_t start = 0; start < output.size();) {
    const auto end = output.find("\r\n", start);
    if (end == string::npos) {
      std::cout << output.substr(start);
      break;
    }
    std::cout << output.substr(start, end - start) << '\n';
    start = end + 2;
  }
  return status;
}
