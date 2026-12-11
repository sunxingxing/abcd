// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TOOLS_EXPORT_DIRECTORY_H_
#define ABCD_TOOLS_EXPORT_DIRECTORY_H_

#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <locale>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#if !defined(_WIN32)
#include <cerrno>
#include <sys/stat.h>
#endif

namespace abcd::tools {

inline std::filesystem::path DefaultExportPath(const std::filesystem::path& input,
    std::chrono::system_clock::time_point now = std::chrono::system_clock::now()) {
  const auto seconds = std::chrono::floor<std::chrono::seconds>(now);
  const auto microseconds = std::chrono::duration_cast<std::chrono::microseconds>(now - seconds).count();
  const auto time = std::chrono::system_clock::to_time_t(seconds);
  std::tm local{};
#if defined(_WIN32)
  if (localtime_s(&local, &time) != 0)
#else
  if (!localtime_r(&time, &local))
#endif
    throw std::runtime_error("cannot format output directory timestamp");
  std::ostringstream timestamp;
  timestamp.imbue(std::locale::classic());
  timestamp << '_' << std::put_time(&local, "%Y%m%d_%H%M%S_")
            << std::setfill('0') << std::setw(6) << microseconds;
  auto name = input.filename();
  name += timestamp.str();
  return input.parent_path() / name;
}

// Claim the final directory atomically. Existing entries, including symlinks,
// are never reused. No owner deletes or renames this directory on task exit:
// users may open generated files while recovery is still running.
inline std::filesystem::path CreateExportDirectory(const std::filesystem::path& requested,
    std::error_code& error) {
  error.clear();
  if (requested.filename().empty() || requested.filename() == "." || requested.filename() == "..") {
    error = std::make_error_code(std::errc::invalid_argument);
    return {};
  }
  if (const auto parent = requested.parent_path(); !parent.empty()) {
    std::filesystem::create_directories(parent, error);
    if (error) return {};
  }
  auto candidate = requested;
  constexpr unsigned kClaimAttempts = 64;
  constexpr unsigned kRandomWords = 4;
  constexpr unsigned kHexDigitsPerWord = 8;
  for (unsigned attempt = 0; attempt < kClaimAttempts; ++attempt) {
#if defined(_WIN32)
    if (std::filesystem::create_directory(candidate, error)) return candidate;
#else
    // Preserve mkdtemp's owner-only mode without exposing a chmod window.
    if (mkdir(candidate.c_str(), S_IRWXU) == 0) {
      error.clear();
      return candidate;
    }
    error = {errno, std::generic_category()};
#endif
    if (error && error != std::errc::file_exists) return {};
    std::random_device random;
    std::ostringstream suffix;
    suffix.imbue(std::locale::classic());
    suffix << '_' << std::hex << std::setfill('0');
    for (unsigned word = 0; word < kRandomWords; ++word)
      suffix << std::setw(kHexDigitsPerWord) << static_cast<std::uint32_t>(random());
    candidate = requested;
    candidate += suffix.str();
  }
  error = std::make_error_code(std::errc::file_exists);
  return {};
}

}  // namespace abcd::tools
#endif
