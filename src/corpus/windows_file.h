// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_CORPUS_WINDOWS_FILE_H_
#define ABCD_CORPUS_WINDOWS_FILE_H_

#include <windows.h>

#include <filesystem>
#include <random>

namespace abcd::corpus::detail {
class WindowsHandle {
 public:
  explicit WindowsHandle(HANDLE handle = INVALID_HANDLE_VALUE) : handle_(handle) {}
  ~WindowsHandle() { if (*this) CloseHandle(handle_); }
  WindowsHandle(const WindowsHandle&) = delete;
  WindowsHandle& operator=(const WindowsHandle&) = delete;
  WindowsHandle(WindowsHandle&& other) noexcept : handle_(other.Release()) {}
  explicit operator bool() const { return handle_ && handle_ != INVALID_HANDLE_VALUE; }
  HANDLE Get() const { return handle_; }
  HANDLE Release() {
    const auto result = handle_;
    handle_ = INVALID_HANDLE_VALUE;
    return result;
  }
 private:
  HANDLE handle_;
};

inline bool WindowsPlainFile(HANDLE file, bool directory = false) {
  FILE_ATTRIBUTE_TAG_INFO attributes{};
  if (GetFileType(file) != FILE_TYPE_DISK ||
      !GetFileInformationByHandleEx(file, FileAttributeTagInfo, &attributes, sizeof(attributes)))
    return false;
  return !(attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
      ((attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory;
}

inline std::filesystem::path WindowsTemporarySibling(const std::filesystem::path& destination) {
  std::random_device random;
  auto path = destination;
  path += L".partial.";
  // Callers claim the candidate atomically and handle collisions.
  for (unsigned i = 0; i < 4; ++i) path += std::to_wstring(random()) + L"-";
  return path;
}
}  // namespace abcd::corpus::detail

#endif  // ABCD_CORPUS_WINDOWS_FILE_H_
