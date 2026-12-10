#ifndef ABCD_TOOLS_STAGED_TREE_H_
#define ABCD_TOOLS_STAGED_TREE_H_

#if defined(_WIN32)
#include "../src/corpus/windows_file.h"
#else
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#endif
#include <cstdlib>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <utility>

namespace abcd::tools {
class StagedTree {
 public:
  explicit StagedTree(const std::filesystem::path& destination) {
#if defined(_WIN32)
    auto candidate = corpus::detail::WindowsTemporarySibling(destination);
    std::error_code error;
    if (std::filesystem::create_directory(candidate, error)) path = std::move(candidate);
#else
    auto pattern = destination.string() + ".partial.XXXXXX";
    if (mkdtemp(pattern.data())) path = pattern;
#endif
  }
  ~StagedTree() {
    if (!path.empty() && !retain_) {
      std::error_code ignored;
      std::filesystem::remove_all(path, ignored);
    }
  }
  StagedTree(const StagedTree&) = delete;
  StagedTree& operator=(const StagedTree&) = delete;
  bool Publish(const std::filesystem::path& destination, std::error_code& error) {
    // Host no-replace rename: a racing pre-existing destination, including a
    // symlink, cannot be overwritten. All children were made in our fresh tree.
    // Completed output must survive a failed rename so the caller can recover it.
    retain_ = true;
    error.clear();
#if defined(_WIN32)
    // Indexers and scanners can briefly open a completed child without delete
    // sharing. Bound the wait; permanent failures still retain the output.
    constexpr auto kPublicationWait = std::chrono::seconds(1);
    constexpr DWORD kPublicationRetryMilliseconds = 50;
    const auto deadline = std::chrono::steady_clock::now() + kPublicationWait;
    while (!MoveFileExW(path.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) {
      error = {static_cast<int>(GetLastError()), std::system_category()};
      if ((error.value() != ERROR_ACCESS_DENIED && error.value() != ERROR_SHARING_VIOLATION) ||
          std::chrono::steady_clock::now() >= deadline) return false;
      Sleep(kPublicationRetryMilliseconds);
    }
    error.clear();
#elif defined(__APPLE__)
    if (renamex_np(path.c_str(), destination.c_str(), RENAME_EXCL) != 0) {
      error = {errno, std::generic_category()};
      return false;
    }
#else
    if (renameat2(AT_FDCWD, path.c_str(), AT_FDCWD, destination.c_str(),
                  RENAME_NOREPLACE) != 0) {
      error = {errno, std::generic_category()};
      return false;
    }
#endif
    path.clear();
    return true;
  }
  std::filesystem::path path;
 private:
  bool retain_ = false;
};
}  // namespace abcd::tools
#endif
