// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "export_directory.h"
#include "record_manifest.h"

#include <fstream>
#include <iostream>

namespace {
void Check(bool value, const char* message) {
  if (!value) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}
}

int main() {
  namespace fs = std::filesystem;
  using abcd::tools::CreateExportDirectory;
  using abcd::tools::DefaultExportPath;
  std::tm local{};
  local.tm_year = 2026 - 1900;
  local.tm_mon = 12 - 1;
  local.tm_mday = 10;
  local.tm_hour = 22;
  local.tm_min = 45;
  local.tm_sec = 8;
  local.tm_isdst = -1;
  const auto now = std::chrono::system_clock::from_time_t(std::mktime(&local)) +
      std::chrono::microseconds(123456);
  Check(DefaultExportPath("inputs/modules.abc", now) == "inputs/modules.abc_20261210_224508_123456",
        "keep full filename and format local time to microseconds");
  Check(DefaultExportPath("modules", now) == "modules_20261210_224508_123456",
        "handle inputs without extensions");
  Check(DefaultExportPath("modules.bin", now) == "modules.bin_20261210_224508_123456",
        "preserve arbitrary extensions");
  Check(DefaultExportPath("modules", now - std::chrono::microseconds(123455)) ==
        "modules_20261210_224508_000001", "zero pad fractional seconds");

  std::error_code error;
  const auto workspace = fs::absolute(CreateExportDirectory("export-directory-test", error));
  Check(!error && workspace.parent_path() == fs::current_path() &&
        workspace.filename().string().starts_with("export-directory-test"), "claim confined test workspace");
  const auto requested = workspace / "output";
  const auto first = CreateExportDirectory(requested, error);
  Check(!error && first == requested && fs::is_directory(first), "create final output immediately");
#if !defined(_WIN32)
  Check((fs::status(first).permissions() & fs::perms::all) == fs::perms::owner_all,
        "keep generated source private to the owner");
#endif
  std::ofstream(first / "source.mjs") << "visible source";
  std::ifstream open_source(first / "source.mjs");
  Check(bool(open_source), "read generated source while task owns output");
  const auto second = CreateExportDirectory(requested, error);
  Check(!error && second.parent_path() == workspace && second != first &&
        second.filename().string().starts_with("output_"), "add random suffix on collision");
  Check(fs::file_size(first / "source.mjs") == 14, "never overwrite existing output");
  const auto empty_collision = CreateExportDirectory(second, error);
  Check(!error && empty_collision != second && fs::is_empty(second), "never reuse empty directories");
  const auto blocked_parent = workspace / "file";
  std::ofstream(blocked_parent) << "keep";
  Check(CreateExportDirectory(blocked_parent / "child", error).empty() && bool(error),
        "report permanent filesystem errors");
  Check(fs::file_size(first / "source.mjs") == 14, "unrelated failures retain generated files");
  {
    std::ostringstream manifest;
    abcd::tools::ManifestRows rows(manifest);
    Check(rows.Reorder(first, 1), "create debug manifest spool");
    Check(rows.Append(0, "{}"), "append debug manifest row");
    std::ifstream reader(first / ".manifest-rows");
    Check(bool(reader), "read visible debug spool during export");
    Check(rows.Finish() && manifest.str() == "{}", "finish manifest even when a reader prevents scratch removal");
  }
  open_source.close();
  fs::remove_all(workspace);
}
