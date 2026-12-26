// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <mutex>
#else
#include <csignal>
#include <fcntl.h>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <random>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>

namespace cli_fixture {
namespace fs = std::filesystem;

Workspace::Workspace() : base_(fs::current_path()) {
  root_ = base_ / ("cli-test-" + std::to_string(std::random_device{}()));
  Require(fs::create_directory(root_), "temporary directory");
  fs::current_path(root_);
}

Workspace::~Workspace() {
  std::error_code error;
  fs::current_path(base_, error);
  if (!error) fs::remove_all(root_, error);
  if (error) std::fprintf(stderr, "Cleanup failed for %s\n", root_.string().c_str());
}

#ifndef _WIN32
bool Available(const char* tool) {
  std::istringstream paths(std::getenv("PATH") ? std::getenv("PATH") : "");
  for (string dir; std::getline(paths, dir, ':');) {
    const auto file = fs::path(dir) / tool;
    std::error_code error;
    if (fs::is_regular_file(file, error) && access(file.c_str(), X_OK) == 0) return true;
  }
  return false;
}

#endif

void Require(bool ok, const string& message) {
  if (!ok) throw std::runtime_error(message);
}

string Read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    const auto utf8 = path.u8string();
    throw std::runtime_error(string(utf8.begin(), utf8.end()));
  }
  return {std::istreambuf_iterator<char>(input), {}};
}

namespace {
int Execute(const std::vector<string>& args, const char* output, bool combine = false,
            std::chrono::milliseconds timeout = {}, const char* error_output = nullptr,
            [[maybe_unused]] bool utf8 = false) {
  Require(!args.empty(), "empty command");
#ifdef _WIN32
  // Pass paths and options directly, without an intervening shell.
  const auto path = [utf8](const string& arg) {
    return utf8 ? fs::path(std::u8string(arg.begin(), arg.end())) : fs::path(arg);
  };
  std::wstring command;
  for (const auto& arg : args) {
    if (!command.empty()) command += L' ';
    command += L'"';
    size_t slashes = 0;
    for (auto c : path(arg).wstring()) {
      if (c == L'\\') {
        ++slashes;
        continue;
      }
      command.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
      slashes = 0;
      command += c;
    }
    command.append(2 * slashes, L'\\');
    command += L'"';
  }
  // Do not inherit a sibling launch's capture handles. Release before waiting.
  static std::mutex launch;
  std::unique_lock lock(launch);
  const auto out_path = output ? path(output) : fs::path{};
  const auto err_path = error_output ? path(error_output) : fs::path{};
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  if (output) {
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    startup.hStdOutput = CreateFileW(out_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                     &security, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(startup.hStdOutput != INVALID_HANDLE_VALUE, "open stdout");
    startup.hStdError = combine ? startup.hStdOutput : GetStdHandle(STD_ERROR_HANDLE);
    if (error_output) {
      startup.hStdError = CreateFileW(err_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                     &security, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (startup.hStdError == INVALID_HANDLE_VALUE) {
        CloseHandle(startup.hStdOutput);
        throw std::runtime_error("open stderr");
      }
    }
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.dwFlags = STARTF_USESTDHANDLES;
  }
  PROCESS_INFORMATION process{};
  const auto started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                                       CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
  if (error_output) CloseHandle(startup.hStdError);
  if (output) CloseHandle(startup.hStdOutput);
  lock.unlock();
  Require(started, "cannot start " + args.front());
  CloseHandle(process.hThread);
  DWORD status = 0;
  const auto wait = WaitForSingleObject(process.hProcess,
      timeout.count() ? static_cast<DWORD>(timeout.count()) : INFINITE);
  if (wait == WAIT_TIMEOUT) {
    TerminateProcess(process.hProcess, 1);
    WaitForSingleObject(process.hProcess, INFINITE);
    CloseHandle(process.hProcess);
    throw std::runtime_error("timeout: " + args.front());
  }
  const bool done = wait == WAIT_OBJECT_0 && GetExitCodeProcess(process.hProcess, &status);
  CloseHandle(process.hProcess);
  Require(done, "cannot wait for " + args.front());
  return static_cast<int>(status);
#else
  std::vector<char*> command;
  for (const auto& arg : args) command.push_back(const_cast<char*>(arg.c_str()));
  command.push_back(nullptr);
  const auto child = fork();
  Require(child >= 0, "fork failed");
  if (!child) {
    // Use only descriptor operations between fork and exec in concurrent captures.
    if (error_output) {
      const auto redirect = [](const char* file, int target) {
        const int fd = open(file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, target) < 0) _exit(126);
        if (fd != target) close(fd);
      };
      redirect(output, STDOUT_FILENO);
      redirect(error_output, STDERR_FILENO);
    } else if (output && !std::freopen(output, "wb", stdout)) _exit(126);
    if (combine && dup2(STDOUT_FILENO, STDERR_FILENO) < 0) _exit(126);
    if (command.front()[0] == '/') execv(command.front(), command.data());
    else execvp(command.front(), command.data());
    _exit(errno == ENOENT ? 127 : 126);
  }
  int status;
  if (!timeout.count()) {
    while (waitpid(child, &status, 0) < 0)
      if (errno != EINTR) throw std::runtime_error("waitpid failed");
  } else {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
      const auto result = waitpid(child, &status, WNOHANG);
      if (result == child) break;
      if (result < 0 && errno != EINTR) throw std::runtime_error("waitpid failed");
      if (std::chrono::steady_clock::now() >= deadline) {
        kill(child, SIGKILL);
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
        throw std::runtime_error("timeout: " + args.front());
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  Require(WIFEXITED(status), args.front() + " terminated by signal");
  return WEXITSTATUS(status);
#endif
}
}  // namespace

SeparateResult RunSeparate(const std::vector<string>& args) {
  const auto status = Execute(args, "command.stdout", false, {}, "command.stderr");
  return {status, Read("command.stdout"), Read("command.stderr")};
}

SeparateResult RunSeparate(const std::vector<string>& args, const fs::path& capture_prefix) {
  const auto prefix = capture_prefix.u8string();
  const string base(prefix.begin(), prefix.end());
  const auto out = base + ".stdout";
  const auto err = base + ".stderr";
  const auto status = Execute(args, out.c_str(), false, {}, err.c_str(), true);
  return {status, Read(prefix + u8".stdout"), Read(prefix + u8".stderr")};
}

Result RunCombined(const std::vector<string>& args) {
  return {Execute(args, "command.stdout", true), Read("command.stdout")};
}

Result RunCombined(const std::vector<string>& args, std::chrono::milliseconds timeout) {
  Require(timeout.count() > 0 && timeout.count() < 0xffffffffLL, "invalid command timeout");
  return {Execute(args, "command.stdout", true, timeout), Read("command.stdout")};
}

Result Run(const std::vector<string>& args) {
  return {Execute(args, "command.stdout"), Read("command.stdout")};
}

void RunTo(const std::vector<string>& args, const char* output, int expected) {
  const int status = Execute(args, output);
  Require(status == expected,
          args.front() + " unexpected process status " + std::to_string(status));
}

string RunChecked(const std::vector<string>& args, int expected) {
  RunTo(args, "command.stdout", expected);
  return Read("command.stdout");
}
string RunChecked(const std::vector<string>& args, std::chrono::milliseconds timeout) {
  Require(timeout.count() > 0 && timeout.count() < 0xffffffffLL, "invalid command timeout");
  const auto status = Execute(args, "command.stdout", false, timeout);
  Require(status == 0, args.front() + " unexpected process status " + std::to_string(status));
  return Read("command.stdout");
}
}  // namespace cli_fixture
